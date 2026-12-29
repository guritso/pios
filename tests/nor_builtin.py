"""Verify resident PT_LOAD bytes, memory layout and real terminal execution."""
import argparse
import struct
import subprocess
import sys
from pathlib import Path

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
from arm import Vita
from boot_ab import END, START
from check_ram import check_nor_size
from tty_wire import foreground_id

def image(build):
    symbols={}
    for row in subprocess.check_output(["llvm-nm","-S","--defined-only",build/"arm/pios.elf"],text=True).splitlines():
        fields=row.split()
        if len(fields)==4 and fields[3] in {"__image_start","sh_elf","apps_elf","board_data"}:
            symbols[fields[3]]=(int(fields[0],16),int(fields[1],16))
    raw=(build/"pios.bin").read_bytes()
    start=symbols["__image_start"][0]
    def resource(name):
        addr,n=symbols[name]
        return raw[addr-start:addr-start+n]
    writable=[]
    for tag,name in (("sh_elf","sh_user.elf"),("apps_elf","applets.elf")):
        elf=(build/"arm"/name).read_bytes()
        entry,phoff=struct.unpack_from("<II",elf,24)
        step,n=struct.unpack_from("<HH",elf,42)
        assert elf[:6]==b"\x7fELF\1\1" and entry==0x400001
        segments=[struct.unpack_from("<8I",elf,phoff+i*step) for i in range(n)]
        loads=[p for p in segments if p[0]==1]
        assert len(loads)==2
        assert loads[0][2]==0x400000 and loads[0][6]==5
        assert loads[1][2]%4096==0 and loads[1][6]==6
        writable.append((loads[1][4],loads[1][5]))
        end=max([phoff+n*step]+[p[1]+p[4] for p in loads if p[4]])
        expected=bytearray(elf[:end]) # Files without debug/section headers by design.
        struct.pack_into("<I",expected,32,0)
        struct.pack_into("<HHH",expected,46,0,0,0)
        assert resource(tag)==expected,(tag,"kernel must contain exact normalized ELF bytes")
    return raw,resource("board_data") if "board_data" in symbols else None,writable

def execute(build):
    v=Vita(build=build)
    try:
        tty=v.call("tty_vt_prepare",0)
        def call(fn,line,*args):
            v.cpu.mem_write(v.buffer,line.encode()+b"\0")
            dst=v.buffer+256
            v.cpu.mem_write(dst,bytes(208))
            v.call(fn,tty,v.buffer,*args,dst)
            return bytes(v.cpu.mem_read(dst,208)).split(b"\0",1)[0].decode()
        def command(line):
            r=call("shell_service",line)
            ticket=foreground_id(r)
            if ticket:
                for _ in range(128):
                    r=call("tty_foreground",ticket,0)
                    if r.startswith("done\n"):return r[5:].strip()
                raise AssertionError((line,"foreground timeout",r))
            return r.strip()
        for cmd,value in [("sh -c 'echo boot-shell'","boot-shell"),("id","uid=0 gid=0"),
                          ("file -b /bin/sh","ELF 32-bit LSB executable, ARM"),
                          ("echo copied >/tmp/probe",""),("cat /tmp/probe","copied")]:
            actual=command(cmd)
            assert actual==value,(cmd,actual,value)
        # Inject the in-memory result of a validated previous-boot snapshot.
        rows=subprocess.check_output(["llvm-nm",build/"arm/pios.elf"],text=True)
        address=next(int(row.split()[0],16) for row in rows.splitlines() if row.endswith(" b prior"))
        v.cpu.mem_write(address,struct.pack("<6I",0x31474c4b,2,17,456,3,1)+b"last event\0")
        actual=command("dmesg --previous")
        assert "reboot requested" in actual and "last event" in actual,actual
    finally:v.close()

def main():
    parser=argparse.ArgumentParser()
    parser.add_argument("build",type=Path)
    parser.add_argument("--compare",type=Path,help="same source with legacy builtin flags")
    ns=parser.parse_args()
    cap=END-START
    assert check_nor_size(cap)==0 and check_nor_size(1)==cap-1
    for n in (0,cap+1):
        try:check_nor_size(n)
        except SystemExit:pass
        else:raise AssertionError(("out of budget",n))
    raw,board,writable=image(ns.build)
    stored=(ns.build/"zImage").stat().st_size
    print(f"Encoded A/B payload {stored} B; {check_nor_size(stored)} B spare")
    if ns.compare:
        old,oldboard,oldwritable=image(ns.compare)
        assert board is not None and oldboard==board,"board provisioning bytes changed"
        assert oldwritable==writable,"new writable userspace data/BSS"
        print(f"Matched build: {len(old)-len(raw)} B saved; board bytes and writable segments identical")
    execute(ns.build)
    print("NOR ARM: exact resident ELF bytes, shell/exec, multicall and filesystem I/O OK")
if __name__=="__main__":main()
