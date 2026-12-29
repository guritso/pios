"""Stock OpenSSH sftp and scp against the ARM server on a disposable FAT."""
import hashlib
import os
import random
import signal
import struct
import subprocess
import sys
import tempfile
import time
import zlib
from pathlib import Path
from pyfatfs.PyFatFS import PyFatFS

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from emulator_ssh import EmulatorSSH


def png():
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind+data))
    rng = random.Random(182)
    rows = b"".join(b"\0"+rng.randbytes(160*3) for _ in range(128))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR",struct.pack(">2I5B",160,128,8,2,0,0,0))
            + chunk(b"IDAT",zlib.compress(rows))+chunk(b"IEND",b""))


def run(folder):
    card = folder / "source.img"
    subprocess.run(["mkfs.fat","-C","-F","16",card,"16384"],check=True,capture_output=True)
    screen = png()
    bulk = random.Random(732).randbytes(131411)
    with PyFatFS(str(card)) as f:
        f.makedirs("/pictures/screenshot")
        f.writebytes("/pictures/screenshot/frame.png", screen)
        f.writebytes("/pictures/bulk.bin", bulk)
        f.writebytes("/pictures/empty.bin", b"")
        f.makedir("/pictures/This is a directory")
        # Synthetic ordinary files, not SSH credentials or actual swap/Rin data.
        f.makedirs("/home/1000")
        user_fixture = b"fixture home text"
        f.writebytes("/home/1000/keep.txt", user_fixture)
        f.writebytes("/swap", b"fixture inactive storage")
        rin_legacy = ("rin-ctr.txt","rin-ctr2.txt","rinout0.bin","rinout1.bin",
                      "rinrecv.bin","rinmsg.lck","rin-in.txt","rin-out.txt",
                      "rin-net.txt","rin-service.log")
        for name in rin_legacy:
            f.writebytes("/"+name,b"synthetic private fixture")
        f.writebytes("/pictures/home.txt",b"public path with similar name")
        f.writebytes("/rin-notes.txt",b"public unrelated file")
        for i in range(19):
            f.writebytes(f"/pictures/item{i:02}.txt", f"{i}".encode())
    ssh = EmulatorSSH(port=0,state=folder/"ssh",build=os.getenv("PIOS_SFTP_BUILD","build-pan-test"),card_image=card)
    vita = ssh.boot()
    # This fixture uses only resident applets and has no SD executable pin.
    # Use the actual volume guard: LTO may inline the old handle-only symbol.
    busy_guard = "sd_volume_busy" if "sd_volume_busy" in vita.addr else "fd_volume_busy"
    def sd_busy():
        return vita.call(busy_guard, 1)
    now = 0
    scratch = vita.call("malloc", 8)
    assert scratch
    sample = False
    peak = 0
    children = []
    env = dict(os.environ, SSH_ASKPASS=str(ssh.askpass), SSH_ASKPASS_REQUIRE="force", DISPLAY=":0")
    cfg = ["-F",str(ssh.config)]
    dest = "pios-emulator"
    def used_ram():
        assert vita.call("ram_usage_bytes",scratch,scratch+4)
        return int.from_bytes(vita.cpu.mem_read(scratch,4),"little")
    injected = None
    def delayed_cm4():
        # Model a completed CM4 timer RPC left unread across a slow SD
        # operation, then withhold the very next completion. Keep the real
        # ARM lwIP, DHCP server, SSH PTY and SFTP transfer running.
        lane = 0x30100520
        vita.cpu.mem_map(0x30100000,4096)
        def read(addr):
            return int.from_bytes(vita.cpu.mem_read(addr,4),"little")
        nic = read(vita.addr["netif_default"])
        ip, mask, gw = struct.unpack("<III",vita.cpu.mem_read(nic,12))
        assert ip and mask and gw
        stamp = read(vita.addr["uptime_ms"])
        for addr,value in ((lane-4,0x89abcdef),(lane+192,0x76543210),
                           (lane+4,0x31435052),(lane+8,gw),(lane+12,ip),
                           (lane+20,mask),(lane+28,1),(lane+36,1),
                           (lane,1),(lane+96,1)):
            vita.put(addr,value)
        vita.cpu.mem_write(vita.addr["started"],b"\x01")
        for name,value in (("submitted",1),("pending_mode",5),
                           ("sent_at",(stamp-215)&0xffffffff),
                           ("stack_timer",(stamp-215)&0xffffffff)):
            vita.put(vita.addr[name],value)
        vita.call("pan_stack_poll")
        assert read(vita.addr["delayed_replies"])==1 and vita.cpu.mem_read(vita.addr["bound"],1)[0]
        assert read(lane)==2 and read(lane+96)==1 and not read(vita.addr["expired"])
        vita.put(vita.addr["sent_at"],(stamp-500)&0xffffffff)
        vita.call("pan_stack_poll")
        assert read(vita.addr["expired"])==1 and read(vita.addr["handoff"])
        assert read(nic)==ip and vita.call("pan_lease_up",nic)
        assert read(vita.addr["handoff"]), "DHCP must actually be renegotiating"
        return nic,ip
    def step():
        nonlocal now, peak, injected
        now += 8
        ssh.step(vita,now)
        if sample and not injected and sd_busy():
            injected = delayed_cm4()
        if sample and now % 32 == 0:
            peak=max(peak,used_ram())
        time.sleep(.0006)
    def pump(fn, label, seconds=240):
        end=time.monotonic()+seconds
        while time.monotonic()<end:
            if fn(): return
            step()
        raise AssertionError("timed out: "+label+"; ARM events: "+repr(vita.events[-6:]))
    def launch(args):
        proc=subprocess.Popen(args,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,
                              start_new_session=True,env=env,cwd=folder)
        children.append(proc)
        return proc
    def batch(commands, ok=True):
        proc=launch(["sftp",*cfg,"-oBatchMode=no","-b","-",dest])
        proc.stdin.write(commands.encode()); proc.stdin.close()
        pump(lambda: proc.poll() is not None,"sftp "+commands)
        output=proc.stdout.read().decode(errors="replace")
        assert (proc.returncode==0)==ok, (commands,proc.returncode,output)
        return output
    def scp(source,target,ok=True):
        proc=launch(["scp",*cfg,source,target])
        proc.stdin.close()
        pump(lambda: proc.poll() is not None,"scp")
        output=proc.stdout.read().decode(errors="replace")
        assert (proc.returncode==0)==ok,(source,target,proc.returncode,output)
    def client_count():
        val=vita.cpu.mem_read(vita.addr["clients"],4)
        return int.from_bytes(val,"little")
    try:
        pump(lambda: vita.cpu.mem_read(vita.addr["online"],1)[0],"DHCP")
        terminal=launch(["ssh",*cfg,"-tt",dest])
        os.set_blocking(terminal.stdout.fileno(),False)
        termout=bytearray()
        def heard(s):
            termout.extend(terminal.stdout.read() or b"")
            return s in termout
        pump(lambda:heard(b"~ $ "),"concurrent PTY login")
        terminal.stdin.write(b"bt audio off\n")
        terminal.stdin.flush()
        pump(lambda:heard(b"EPERM: local console required"),"remote Bluetooth mutation refused")
        print("SSH PTY cannot mutate local Bluetooth controls",flush=True)
        terminal.stdin.write(b"swapon --show\n"); terminal.stdin.flush()
        pump(lambda:heard(b"No active swap"),"fixture swap file is inactive")
        baseline=used_ram()
        sample=True
        listing=batch("pwd\nls /sd\nls /sd/pictures\nget /sd/pictures/screenshot/frame.png frame.png\nquit\n")
        sample=False
        assert injected and terminal.poll() is None
        pump(lambda: vita.cpu.mem_read(vita.addr["handoff"],4)==bytes(4), "ARM DHCP handoff")
        assert vita.call("pan_lease_up",injected[0]) and vita.cpu.mem_read(vita.addr["online"],1)[0]
        assert int.from_bytes(vita.cpu.mem_read(injected[0],4),"little")==injected[1]
        print("215 ms delayed CM4 reply, missing next reply and live ARM DHCP handoff OK",flush=True)
        assert "Remote working directory: /sd" in listing,listing
        assert all(f"item{i:02}.txt" in listing for i in range(19)),listing
        assert "This is a directory" in listing,listing
        assert "ssh.pwd" not in listing and "PIOS-TMP" not in listing,listing
        # The output echoes the commands; match names in the actual listing.
        fields = {field.casefold() for field in listing.split() if field.startswith("/sd/")}
        assert all("/sd/"+n.casefold() not in fields for n in ("home","swap","tmp",*rin_legacy)),listing
        assert {"/sd/rin-notes.txt","/sd/pictures/home.txt"} <= fields,listing
        assert (folder/"frame.png").read_bytes()==screen
        print(f"sftp get: exact {len(screen)}-byte PNG, sha256={hashlib.sha256(screen).hexdigest()}; directory paging OK",flush=True)
        print(f"ARM RAM sampled during second SSH/SFTP session vs. first PTY alone: +{peak-baseline} B (includes SSH/TCP and FAT I/O)",flush=True)
        (folder/"resume.bin").write_bytes(bulk[:8007])
        batch("reget /sd/pictures/bulk.bin resume.bin\nget /sd/pictures/empty.bin empty.bin\nquit\n")
        assert (folder/"resume.bin").read_bytes()==bulk and (folder/"empty.bin").read_bytes()==b""
        scp(dest+":/sd/pictures/bulk.bin","scp.bin")
        assert (folder/"scp.bin").read_bytes()==bulk
        print("scp: exact 131411-byte download; sftp reget from non-aligned offset and empty file OK",flush=True)
        scp("frame.png",dest+":/sd/pictures/upload.bin")
        batch("get /sd/pictures/upload.bin roundtrip.bin\n"
              "-put scp.bin /sd/pictures/screenshot/frame.png\n"
              "-rm /sd/pictures/screenshot/frame.png\n"
              "-get /sd/eTc/host.der denied0\n"
              "-get /sd/pictures/../../etc/ssh.pwd denied1\n"
              "-get /proc/tasks denied2\n"
              "-get /sd/TMP/OWNER.PIO denied8\n"
              "-get /sd/PIOS-TMP denied3\n"
              "-put frame.png /sd/REPO.URL\n"
              "-get /sd/home/1000/keep.txt denied4\n"
              "-get /sd/swap denied5\n"
              "-get /sd/rin-in.txt denied6\n"
              "-get /sd/rin-ctr.txt denied7\n"
              "get /sd/pictures/screenshot/frame.png preserved.png\nquit\n")
        assert (folder/"roundtrip.bin").read_bytes()==screen
        assert (folder/"preserved.png").read_bytes()==screen
        assert not list(folder.glob("denied*"))
        print("New-file upload and download round-trip; overwrite, remove and private namespaces refused",flush=True)
        # Keep the administrator PTY and the new-file public transfer profile
        # available. All test records originated on this disposable guest card.
        terminal.stdin.write(b"cat /home/1000/keep.txt\r"); terminal.stdin.flush()
        pump(lambda:heard(user_fixture),"root PTY retains ordinary home access")
        terminal.stdin.write(b"pwd\r"); terminal.stdin.flush()
        pump(lambda:heard(b"/root\r") or heard(b"/root\n"),"uninterrupted PTY")
        # Drop the emulated PAN link during an actual OpenSSH file transfer.
        # The normal kernel service-poll path must release every handle.
        interrupted=launch(["scp",*cfg,"-l","32",dest+":/sd/pictures/bulk.bin","interrupted.bin"])
        pump(lambda:sd_busy()!=0,"transfer has an open SD handle")
        vita.put(vita.addr["online"],0)
        vita.call("schedule",now)
        assert not client_count() and not sd_busy()
        pump(lambda: interrupted.poll() is not None and terminal.poll() is not None,"closed sockets")
        assert interrupted.returncode!=0
        pump(lambda:not client_count(),"all file/channel handles released")
        scp(dest+":/sd/pictures/screenshot/frame.png","again.png")
        assert (folder/"again.png").read_bytes()==screen
        pump(lambda:not client_count(),"reconnected client cleanup")
        assert sd_busy()==0,"SD left pinned by SFTP"
        print("Concurrent OpenSSH PTY survived transfer; PAN link loss, reconnect and descriptor release OK",flush=True)
        # Deliberately alter only the auxiliary FAT header of this disposable
        # guest image. The SFTP preflight must refuse put without changing it.
        boot=vita.card.read(0)
        assert boot[16]==2 and struct.unpack_from("<H",boot,11)[0]==512
        mirror=struct.unpack_from("<H",boot,14)[0]+struct.unpack_from("<H",boot,22)[0]
        fat=bytearray(vita.card.read(mirror)); fat[3]^=0x80; vita.card.write(mirror,fat)
        before=hashlib.sha256(ssh.card.read_bytes()).digest()
        batch("put frame.png /sd/pictures/refused.bin\n",False)
        assert hashlib.sha256(ssh.card.read_bytes()).digest()==before
        print("Upload refused on divergent FAT copies; disposable card byte-for-byte unchanged",flush=True)
    finally:
        for p in children:
            if p.poll() is None:
                os.killpg(p.pid,signal.SIGKILL); p.wait()
        vita.call("free",scratch)
        vita.close(); ssh.close()


if __name__=="__main__":
    with tempfile.TemporaryDirectory(prefix="pios-sftp-") as td:
        run(Path(td))
