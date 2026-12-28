"""Actual ARM wolfSSL/lwIP through a disposable virtual PAN and local TLS server.

The fixture replaces only DNS resolution and hardware RTC readings; actual
TLS certificates, records, HTTP bytes, network path and SD trust are real.
Never connects to public services or uses a physical phone/card.
"""
import datetime
import os
import socket
import ssl
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from pyfatfs.PyFatFS import PyFatFS
from unicorn import UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_LR, UC_ARM_REG_PC

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
from arm import Vita
from pan_card import setup_record

def openssl(*args):
    subprocess.run(["openssl",*map(str,args)],check=True,capture_output=True)

def root_cert(d,name,ecc=False,subject=None):
    key=d/(name+".key"); cert=d/(name+".pem")
    openssl("req","-x509","-newkey",*(("ec","-pkeyopt","ec_paramgen_curve:secp384r1") if ecc else ("rsa:4096",)),"-nodes","-sha256","-days","30","-subj","/CN="+(subject or name),
            "-addext","basicConstraints=critical,CA:TRUE","-addext","keyUsage=critical,keyCertSign,cRLSign",
            "-addext","authorityKeyIdentifier=none",
            "-keyout",key,"-out",cert)
    return key,cert

def leaf(d,name,ca,domain,days=30,ecc=False):
    key=d/(name+".key"); csr=d/(name+".csr"); cert=d/(name+".pem"); ext=d/(name+".ext")
    san_type="IP" if domain[0].isdigit() else "DNS"
    ext.write_text("basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=serverAuth\nsubjectAltName="+san_type+":"+domain+"\n")
    openssl("req","-new","-newkey",*(("ec","-pkeyopt","ec_paramgen_curve:prime256v1") if ecc else ("rsa:2048",)),"-nodes","-subj","/CN="+domain,"-keyout",key,"-out",csr)
    openssl("x509","-req","-in",csr,"-CA",ca[1],"-CAkey",ca[0],"-set_serial",str(1+len(name)),
            "-days",str(days),"-sha256","-extfile",ext,"-out",cert)
    return key,cert

def ca_sign(d,name,subject,signer,key=None,days=30):
    """A CA signed by another CA; reuse key to model a cross-signed root."""
    if key is None:
        key=d/(name+".key")
        openssl("ecparam","-name","secp384r1","-genkey","-noout","-out",key)
    csr=d/(name+".csr"); cert=d/(name+".pem"); ext=d/(name+".ext")
    ext.write_text("basicConstraints=critical,CA:TRUE\nkeyUsage=critical,keyCertSign,cRLSign\nsubjectKeyIdentifier=hash\nauthorityKeyIdentifier=keyid\n")
    openssl("req","-new","-key",key,"-subj","/CN="+subject,"-out",csr)
    openssl("x509","-req","-in",csr,"-CA",signer[1],"-CAkey",signer[0],"-set_serial",str(100+len(name)),
            "-days",str(days),"-sha256","-extfile",ext,"-out",cert)
    return key,cert

def chain_leaf(d,name,issuer,chain,ecc=False):
    key,cert=leaf(d,name,issuer,"vita.test",ecc=ecc)
    cert.write_bytes(cert.read_bytes()+b"".join(c[1].read_bytes() for c in chain))
    return key,cert

def run(d):
    good_ca=root_cert(d,"trusted");wrong_ca=root_cert(d,"untrusted")
    certs={"good":leaf(d,"good",good_ca,"vita.test"),"wrongname":leaf(d,"wrongname",good_ca,"wrong.test"),
           "wrongca":leaf(d,"wrongca",wrong_ca,"vita.test"),"expired":leaf(d,"expired",good_ca,"vita.test",1),
           "ip":leaf(d,"ip",good_ca,"10.0.2.2"),"wrongip":leaf(d,"wrongip",good_ca,"10.0.2.3")}
    # Server sends trusted root cross-signed by an absent old CA; clients
    # must be able to terminate at the actual trusted key instead.
    cross=ca_sign(d,"cross","trusted",wrong_ca,key=good_ca[0])
    intermediate=ca_sign(d,"intermediate","intermediate",good_ca)
    certs["crossgood"]=chain_leaf(d,"crossgood",intermediate,(intermediate,cross))
    # Same subject name but different key must not become a trust anchor.
    rogue=ca_sign(d,"rogue","trusted",wrong_ca)
    rogue_inter=ca_sign(d,"rogueinter","intermediate",rogue)
    certs["crosswrong"]=chain_leaf(d,"crosswrong",rogue_inter,(rogue_inter,rogue))
    # A peer must not gain trust from the locally configured root
    # self-signature optimization: same subject, different key, no AKID.
    self_rogue=root_cert(d,"self-rogue",ecc=True,subject="trusted")
    certs["wrongself"]=chain_leaf(d,"wrongself",self_rogue,(self_rogue,))

    expired_inter=ca_sign(d,"expiredinter","intermediate",good_ca,days=1)
    certs["crossexpired"]=chain_leaf(d,"crossexpired",expired_inter,(expired_inter,cross))
    # Mirror the public site's all-ECC chain: cross-signed P384 root,
    # two P384 intermediate keys, and a P256 ECDSA TLS endpoint.
    ecc_ca=root_cert(d,"trusted-ecc",ecc=True)
    ecc_cross=ca_sign(d,"ecccross","trusted-ecc",wrong_ca,key=ecc_ca[0])
    ecc_inter=ca_sign(d,"eccinter","ecc-intermediate",ecc_ca)
    ecc_issuing=ca_sign(d,"eccissuing","ecc-issuing",ecc_inter)
    certs["eccgood"]=chain_leaf(d,"eccgood",ecc_issuing,(ecc_issuing,ecc_inter,ecc_cross),ecc=True)
    card=d/"card.img"
    subprocess.run(["mkfs.fat","-C","-F","16",str(card),"16384"],check=True,capture_output=True)
    with PyFatFS(str(card)) as fs:
        fs.makedirs("/etc/tls")
        ca_bundle=os.environ.get("PIOS_HTTPS_CA_BUNDLE")
        public=Path(ca_bundle).read_bytes() if ca_bundle else b""
        fs.writebytes("/etc/tls/ca.pem",public+b"\n"+good_ca[1].read_bytes()+ecc_ca[1].read_bytes())
        if public:print("Public CA fixture roots",public.count(b"-----BEGIN CERTIFICATE-----"),"bytes",len(public),flush=True)
        fs.writebytes("/etc/tls.utc-offset",b"-180\n")
    if "--syscfg3" in sys.argv:
        backup=d/"original.img"
        shutil.copyfile(card,backup)
        subprocess.run([sys.executable,"tools/migrate_sysconfig.py",str(backup),"--image",
                        str(card),"--apply","--all-readers-v3"],check=True)
    build=os.environ.get("PIOS_HTTPS_BUILD","build-https")
    v=Vita(card,build=build)
    # RTC yields local civil time, not UTC; ensure offset conversion matters.
    utc=datetime.datetime.now(datetime.timezone.utc)+datetime.timedelta(days=2)
    wall=utc-datetime.timedelta(hours=3)
    def return_value(cpu,value):
        cpu.reg_write(UC_ARM_REG_R0,value);cpu.reg_write(UC_ARM_REG_PC,cpu.reg_read(UC_ARM_REG_LR))
    def rtc(cpu,*_):
        ptr=cpu.reg_read(UC_ARM_REG_R0)
        cpu.mem_write(ptr,struct.pack("<H6B",wall.year,wall.month,wall.day,wall.hour,wall.minute,wall.second,0))
        return_value(cpu,0)
    def dns(cpu,*_):
        ptr=cpu.reg_read(UC_ARM_REG_R0)
        name=bytes(cpu.mem_read(ptr,10)).split(b"\0",1)[0]
        if name==b"vita.test":
            cpu.mem_write(cpu.reg_read(UC_ARM_REG_R1),socket.inet_aton("10.0.2.2"));return_value(cpu,0)
    for sym,hook in (("rtc_read_calendar",rtc),("cm4_resolve",dns)):
        pc=v.addr[sym];v.cpu.hook_add(UC_HOOK_CODE,hook,None,pc,pc)
    v.call("fstab_boot")
    seed=os.urandom(32)+setup_record(bytes(range(6)),"testpass")
    v.cpu.mem_write(v.buffer,seed);assert v.call("loop_start",v.buffer)==0
    seen=[];tick=0; low=10**9
    def memory():
        out=v.buffer+256;assert v.call("heap_scan",out,0,0)==1
        return int.from_bytes(v.cpu.mem_read(out,4),"little")
    class Handler(BaseHTTPRequestHandler):
        def log_message(self,*_):pass
        def do_GET(self):
            seen.append(self.path)
            self.send_response(200)
            if self.path=="/truncated":
                self.send_header("Content-Length","20");self.end_headers();self.wfile.write(b"short");return
            self.send_header("Transfer-Encoding","chunked")
            self.end_headers();self.wfile.write(b"3\r\nTLS\r\n3\r\n-OK\r\n0\r\nX-Result: fixture\r\n\r\n")
    peer,gateway=socket.socketpair(type=socket.SOCK_SEQPACKET)
    with peer,gateway,subprocess.Popen(["build-pan-test/gateway","0"],stdin=gateway) as gw:
        gateway.close();peer.settimeout(.001)
        def step():
            nonlocal tick,low
            tick+=1
            try:data=peer.recv(1600)
            except TimeoutError:data=b""
            if data:v.cpu.mem_write(v.buffer,data)
            v.call("schedule",tick*10)
            n=v.call("loop_io",v.buffer,len(data),instruction_limit=150_000_000)
            assert n<=1600 and gw.poll() is None,(n,gw.returncode)
            if n:peer.sendall(v.cpu.mem_read(v.buffer,n))
            low=min(low,memory())
        def network(op,arg):
            v.cpu.mem_write(v.buffer,arg.encode()+b"\0")
            assert v.call("loop_package",op,v.buffer,v.buffer+256)==0
            return bytes(v.cpu.mem_read(v.buffer+256,208)).split(b"\0")[0].decode()
        def request(kind,path="/fixture"):
            sni=[];host="10.0.2.2" if kind in ("plain","ip","wrongip") else "vita.test"
            if kind!="plain":
                key,cert=certs[kind]
                ctx=ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER);ctx.minimum_version=ssl.TLSVersion.TLSv1_2;ctx.maximum_version=ssl.TLSVersion.TLSv1_2
                ctx.set_ciphers("ECDHE-ECDSA-AES128-GCM-SHA256" if kind=="eccgood" else "ECDHE-RSA-AES128-GCM-SHA256");ctx.load_cert_chain(cert,key)
                ctx.set_servername_callback(lambda sock,name,context:sni.append(name))
            with ThreadingHTTPServer(("127.0.0.1",0),Handler) as http:
                if kind!="plain":http.socket=ctx.wrap_socket(http.socket,server_side=True)
                worker=threading.Thread(target=http.serve_forever,daemon=True);worker.start()
                try:
                    scheme="http" if kind=="plain" else "https"
                    start_tick=tick;start_host=time.monotonic()
                    reply=network(3,f"{scheme}://{host}:{http.server_port}{path}")
                    assert reply.startswith("queued "),reply
                    ticket=reply.split()[1]
                    for _ in range(10000):
                        step();reply=network(5,ticket)
                        if reply!="pending":break
                    assert reply!="pending",kind
                    print(f"{kind}: {10*(tick-start_tick)} simulated ms, {time.monotonic()-start_host:.2f}s host",flush=True)
                    return reply,sni
                finally:
                    # Keep forwarding queued FIN/RST/alert frames while a
                    # failing TLS accept unwinds; do not deadlock the fixture
                    # by waiting for the server before draining the gateway.
                    done=threading.Thread(target=http.shutdown,daemon=True);done.start()
                    end=time.monotonic()+5
                    while done.is_alive() and time.monotonic()<end:step()
                    assert not done.is_alive(),"fixture TLS server did not close"
                    worker.join()
        try:
            for _ in range(1800):
                step()
                if v.cpu.mem_read(v.addr["online"],1)[0]:break
            else:raise AssertionError("DHCP lease missing")
            baseline=memory();print("ARM TLS test heap free before",baseline,flush=True)
            cases=os.environ.get("PIOS_HTTPS_CASES")
            for kind in (cases.split(",") if cases else (("crossgood",) if ca_bundle else ("plain","good","wrongname","wrongca","expired","ip","wrongip","crossgood","crosswrong","wrongself","crossexpired","eccgood","good"))):
                n=len(seen);result,sni=request(kind);print(kind,result,"SNI",sni,"heap free",memory(),flush=True)
                assert sni==([] if kind=="plain" else [None] if kind in ("ip","wrongip") else ["vita.test"]),(kind,sni,result)
                if kind in ("plain","good","ip","crossgood","eccgood"):assert result=="TLS-OK" and len(seen)==n+1,(kind,result,seen)
                else:assert result.startswith("HTTPS verification/handshake failed") and len(seen)==n,(kind,result,seen)
            if not ca_bundle and not cases:
                result,_=request("good","/truncated")
                assert result.startswith(("HTTPS truncated","HTTPS TLS record failed")),result
                print("truncated",result,flush=True)
            print("ARM HTTPS: all selected fixture cases passed; min sampled free",low,flush=True)
        finally:
            v.close();peer.close();gw.terminate()

if __name__=="__main__":
    with tempfile.TemporaryDirectory(dir=os.environ.get("PIOS_HTTPS_BUILD","build-https")) as tmp:run(Path(tmp))
