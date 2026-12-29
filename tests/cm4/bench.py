from concurrent.futures import ThreadPoolExecutor, as_completed
from contextlib import ExitStack
import socket, struct, time, subprocess, re, sys
from perf import peer, ssh
from udp_clients import exercise

def remote(line):
    p = subprocess.run(ssh+[line],capture_output=True,text=True,timeout=40)
    print(line,p.returncode,p.stdout.strip(),flush=True)
    p.check_returncode()
    return p.stdout

def dns(count):
    with socket.socket(socket.AF_INET,socket.SOCK_DGRAM) as s:
        s.settimeout(3)
        s.connect((peer,42427))
        for j in range(count):
            q = struct.pack(">6H",0x2400+j,256,1,0,0,0)+b"\x04vita\x04test\0\0\1\0\1"
            s.send(q)
            r = s.recv(256)
            assert r == q[:2]+bytes.fromhex("85000001000100000000")+q[12:]+bytes.fromhex("c00c00010001000000050004")+socket.inet_aton(peer),r.hex()
            time.sleep(.13)
    return count

def icmp(count):
    with socket.socket(socket.AF_INET,socket.SOCK_DGRAM,socket.IPPROTO_ICMP) as s:
        s.bind(("10.42.77.1",0x4d34))
        s.connect((peer,0))
        s.settimeout(3)
        for j in range(count):
            body = struct.pack(">HH",0x4d34,j)+bytes(range(17+j%16))
            s.send(b"\x08\0\0\0"+body)
            r = s.recv(256)
            assert r[:2] == bytes(2) and r[4:]==body,r.hex()
            time.sleep(.16)
    return count

def tcp(count,small=False):
    with ExitStack() as stack:
        clients = [stack.enter_context(socket.create_connection((peer,42426),timeout=5)) for _ in range(2)]
        total = 0
        for j in range(count):
            data = [bytes((j+k+i*13)&255 for k in range(24 if small else (1,25,95,96,192,257)[j%6])) for i in range(2)]
            for c,b in zip(clients,data):
                c.sendall(b)
            for c,b in zip(clients,data):
                r = bytearray()
                deadline = time.monotonic()+5
                while len(r)<len(b):
                    c.settimeout(max(0.001,deadline-time.monotonic()))
                    chunk = c.recv(len(b)-len(r))
                    if not chunk or time.monotonic() > deadline:
                        raise EOFError((j,len(r),len(b)))
                    r.extend(chunk)
                c.settimeout(5)
                assert r == b,(j,len(r),len(b))
                total += len(b)
            time.sleep(.30 if small else .10)
        for c in clients:
            c.shutdown(socket.SHUT_WR)
            assert not c.recv(1)
    return total

def http():
    text = remote("speedtest http://10.42.77.1:8080/speedtest-1m.bin")
    return int(re.search(r"HTTP 200 1048576B \d+ms\s+(\d+)B/s",text)[1])

def run(group):
    with ThreadPoolExecutor(len(group)) as pool:
        jobs = {pool.submit(fn,*args):fn.__name__ for fn,*args in group}
        for job in as_completed(jobs):
            try:
                print(jobs[job],"OK",job.result(),flush=True)
            except Exception as exc:
                print(jobs[job],"FAILED",repr(exc),flush=True)
                raise
