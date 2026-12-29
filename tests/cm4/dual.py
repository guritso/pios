"""Stock CM4 producer and linked ARM9 RX path with synthetic IRQ29 status."""
import sys
import subprocess
from pathlib import Path
from struct import pack, unpack
from unicorn import UC_HOOK_CODE, Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_MEM_WRITE
from unicorn.arm_const import (UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC,
                               UC_ARM_REG_R0, UC_ARM_REG_PRIMASK)
sys.path.insert(0, str(Path(__file__).resolve().parent))
from instrument import instrument
from replay import Lab, STOCK, VERSION, BUFFERS, word

i, p = instrument((STOCK / "iram.bin").read_bytes(), (STOCK / "psram.bin").read_bytes(),
                  Path("build/rx.bin").read_bytes(), Path("build/publish.bin").read_bytes())
sym = {v[2]: int(v[0], 16) for line in subprocess.check_output(
    ["llvm-nm", "--defined-only", "build/arm/pios.elf"], text=True).splitlines()
       if len(v := line.split()) == 3}


def setup(c):
    worker = Path("build/worker.bin").read_bytes()
    assert Path("build/pios.bin").read_bytes().count(worker) == 1
    c.mem_map(0x10040000,0xc000)
    c.mem_write(0x1003c000, worker)
    c.mem_write(0, i)
    c.mem_write(0x10000000, p)


def raw(data, order):
    data += bytes(len(data) % 2)
    return sum(unpack(order + str(len(data)//2) + "H", data))


def packet(proto, corrupt):
    addr = bytes.fromhex("0a2a4d010a2a4dcf")
    data = bytes(range(251))*5
    body = bytes.fromhex("0016005000000001000000005010200000000000" if proto == 6
                         else "0800000000010001") + data
    pseudo = addr + pack(">HH", proto, len(body)) if proto == 6 else b""
    off = 16 if proto == 6 else 2
    check = 65535 - raw(pseudo + body, ">") % 65535
    body = body[:off] + pack(">H", check ^ corrupt) + body[off+2:]
    ip = pack(">BBHHHBBH", 69, 0, len(body)+20, 100, 0, 64, proto, 0) + addr
    ip = ip[:10] + pack(">H", 65535-raw(ip, ">")%65535) + ip[12:]
    bnep = b"\2\10\0" + ip + body
    payload = pack("<HH", len(bnep), 64) + bnep
    out = b""
    while payload:
        part, payload = payload[:1500], payload[1500:]
        out += b"\2" + pack("<HH", 0x1001 if out else 0x2001, len(part)) + part
    return out


def trial(mode, masked, stale=False, split=1, mixed=False, replay=False):
    lab = Lab(False, observe=setup)
    c = lab.cm
    c.mem_write(0x50000329, bytes([255 if mode else 0]))
    lab.wake(VERSION)
    lab.wake(BUFFERS)
    lab.wake()
    lab.resume()
    c.reg_write(UC_ARM_REG_PRIMASK, masked)
    h = Uc(UC_ARCH_ARM, UC_MODE_ARM)
    for addr, length in [(0x14000000, 0x400000), (0x30100000, 4096),
                         (0x8b000000, 4096), (0x81000000, 0x4000), (0x80000000, 4096)]:
        h.mem_map(addr, length)
    h.mem_write(0x14000000, Path("build/pios.bin").read_bytes())
    end = 0x14300000
    h.mem_write(end+4, b"\x70\x47")
    h.mem_write(sym["receive_packet"], pack("<I", end+5))
    h.mem_write(sym["armed"], b"\1")
    h.mem_write(sym["meter.0"], bytes([mode]))
    h.mem_write(sym["rx_sequence"], pack("<I", 127))
    h.mem_write(0x30100329,bytes([255 if mode else 0]))
    bells = []
    pb, nic, data = end+128, end+256, end+514
    h.mem_write(nic, bytes.fromhex("0a2a4dcfffffff00"))
    h.mem_write(nic+53, b"\x1f")
    replies = []
    from unicorn import UC_HOOK_MEM_INVALID
    h.hook_add(UC_HOOK_MEM_INVALID, lambda u,k,a,*_: print(hex(u.reg_read(UC_ARM_REG_PC)),hex(a),replies))

    def forward(cpu, pc, size, _):
        if cpu.reg_read(UC_ARM_REG_R0) == 4:
            cpu.reg_write(UC_ARM_REG_PC, cpu.reg_read(UC_ARM_REG_LR))
            return
        addr = cpu.reg_read(UC_ARM_REG_R0+1)
        eth = bytes(12) + bytes(cpu.mem_read(addr+9, cpu.reg_read(UC_ARM_REG_R0+2)-9))
        if stale:
            eth = eth[:18] + b"\0e" + eth[20:24] + bytes(2) + eth[26:]
            eth = eth[:24] + pack(">H", 65535-raw(eth[14:34], ">")%65535) + eth[26:]
        cpu.mem_write(data, eth)
        cpu.mem_write(pb, pack("<IIHHBBH", 0, data, len(eth), len(eth), 0, 0, 1))
        cpu.reg_write(UC_ARM_REG_R0, pb)
        cpu.reg_write(UC_ARM_REG_R0+1, nic)
        cpu.reg_write(UC_ARM_REG_PC, sym["bind_input"] | 1)

    def stub(cpu, pc, size, _):
        if pc == sym["tcp_rst_netif"]:
            replies.append(len(bells))
        cpu.reg_write(UC_ARM_REG_R0, 1)
        cpu.reg_write(UC_ARM_REG_PC, cpu.reg_read(UC_ARM_REG_LR))

    h.hook_add(UC_HOOK_CODE, forward, begin=end+4, end=end+4)
    for name in ("tcp_rst_netif", "pbuf_free"):
        h.hook_add(UC_HOOK_CODE, stub, begin=sym[name], end=sym[name])

    def ring(cpu, kind, addr, size, v, _):
        if v & 64:
            assert word(cpu, 0x301003f8) == len(chunk)
            tag = int.from_bytes(cpu.mem_read(0x50000322, 2), "little")
            if mode not in (0, 3) and not masked:
                assert tag & 511 == len(chunk) and word(cpu, 0x50000324) == raw(chunk, "<")
            else:
                assert not tag
            bells.append(v)

    c.hook_add(UC_HOOK_MEM_WRITE, ring, begin=0x52700038, end=0x52700038)
    c.ctl_flush_tb()
    stream = packet(6, 0) + packet(6, 1)
    if mixed:
        stream = b"\xff\x04\x0e\0\x02\x01\x20\xa4\x06" + bytes(1700) + stream
        sizes = [2, 6] + [500]*10
    else:
        sizes = [split, 500, 499, 308-split, 500, 500, 307]
    for n in sizes:
        if not stream:
            break
        chunk, stream = stream[:n], stream[n:]
        c.mem_write(0x50000322, bytes(2))
        c.mem_write(0x50000328,bytes(h.mem_read(0x30100328,2)))
        c.mem_write(0x301005f4, chunk)
        c.reg_write(UC_ARM_REG_R0, len(chunk))
        c.emu_start(0x1000b4bb, 0x1000b4be, count=10000)
        assert c.reg_read(UC_ARM_REG_PC) == 0x1000b4be
        h.mem_write(0x30100322, bytes(c.mem_read(0x50000322, 8)))
        h.mem_write(0x301003f8, bytes(c.mem_read(0x301003f8, 0x400)))
        if replay:
            h.mem_write(0x30100328,bytes([128+((word(h,sym["rx_sequence"])-1)&127)]))
            h.mem_write(0x30100324,bytes(4))
        h.mem_write(0x80000000, pack("<I", 1<<29))
        h.reg_write(UC_ARM_REG_SP, 0x143ff000)
        h.reg_write(UC_ARM_REG_LR, end | 1)
        h.emu_start(sym["mailbox"] | 1, end, count=300000)
        assert h.reg_read(UC_ARM_REG_PC) == end and not word(h, 0x301003f8)
        assert h.mem_read(0x30100322, 2) == bytes(2)
    counts = [word(h, sym["meter."+str(j)]) for j in range(2, 8)]
    effective = 0 if replay or stale or masked or mode == 3 else min(mode, 2)
    print(mode, masked, stale, counts, replies)
    assert not stream and counts == [2, 2*(effective==0), 2*(effective==1), 2*(effective==2), 0, 1]
    assert word(h,sym["class_diff"]) == 0
    if mode:
        assert word(h,sym["wraps"]) == 1
    if replay:
        assert word(h,sym["stale"]) == len(bells)
    if effective and split == 100:
        assert word(h,sym["used_hint"]) == 2
    assert replies == ([9] if mixed else [4])


def prefixes():
    lab = Lab(False, observe=setup)
    c = lab.cm
    lab.wake(VERSION)
    lab.wake()
    lab.resume()
    c.ctl_flush_tb()
    c.mem_write(0x50000329, b"\x81")
    for kind, extra in [(0,12),(2,0),(3,6),(4,6)]:
        for proto, expected in [(6,1),(1,2),(17,3)]:
            data = packet(proto,0)
            prefix = bytearray(data[:9] + bytes([kind]) + bytes(extra) + data[10:32])
            for corrupt in (0,1):
                prefix[12+extra+10] ^= corrupt
                c.mem_write(0x301005f4, bytes(prefix))
                c.mem_write(0x50000322, bytes(2))
                c.reg_write(UC_ARM_REG_R0, len(prefix))
                c.emu_start(0x1000b4bb, 0x1000b4be, count=10000)
                assert c.reg_read(UC_ARM_REG_PC) == 0x1000b4be, (kind,proto,corrupt,hex(c.reg_read(UC_ARM_REG_PC)))
                tag = int.from_bytes(c.mem_read(0x50000322,2),"little")
                assert c.mem_read(0x50000328,1) == b"\x81"
                assert tag == (1+extra//6)*4096 + len(prefix) + 512*(4 if corrupt else expected), (kind,proto,tag)
    print("24 BNEP prefix and IPv4 checksum cases OK")


def rpc_trial():
    lab = Lab(False, observe=setup)
    c = lab.cm
    h = Uc(UC_ARCH_ARM, UC_MODE_ARM)
    h.mem_map(0x14000000, 0x400000)
    h.mem_write(0x14000000, Path("build/pios.bin").read_bytes())
    h.mem_write(sym["meter.0"], pack("<I", 2))
    remote = 0x30100520
    for addr in (0x30100000,0x8b000000,0x81000000):
        h.mem_map(addr, 0x4000)
    h.mem_write(remote-4,pack("<III",0x89abcdef,0,0x31435052))
    h.mem_write(remote+192,pack("<I",0x76543210))
    payload = bytes(j & 255 for j in range(284))
    h.mem_write(0x14320000,payload)

    def send(n):
        h.reg_write(UC_ARM_REG_SP,0x143bf000)
        h.reg_write(UC_ARM_REG_LR,0x143b0001)
        for k,x in enumerate((2,0x14320000,n)):
            h.reg_write(UC_ARM_REG_R0+k,x)
        h.emu_start(sym["send_packet"]|1,0x143b0000,count=30000)
        assert h.reg_read(UC_ARM_REG_PC) == 0x143b0000
        return h.reg_read(UC_ARM_REG_R0)

    def transfer():
        c.mem_write(remote-4,bytes(h.mem_read(remote-4,200)))

    assert send(284) == 0xffffffff and word(h,sym["oversize"]) == 1
    assert send(283) == 0 and word(h,0x301003fc) == 284
    assert h.mem_read(0x30100400,284) == b"\2"+payload[:283]

    def call(name, *args):
        h.reg_write(UC_ARM_REG_SP, 0x143bf000)
        h.reg_write(UC_ARM_REG_LR, 0x143b0001)
        for j, val in enumerate(args):
            h.reg_write(UC_ARM_REG_R0+j, val & 0xffffffff)
        h.emu_start(sym[name]|1, 0x143b0000, count=10000)
        assert h.reg_read(UC_ARM_REG_PC) == 0x143b0000
        return h.reg_read(UC_ARM_REG_R0)

    out = 0x14322000
    for j in range(1, 113):
        now = 25*j
        mode = 1 + j%2
        h.mem_write(sym["meter.0"],pack("<I",mode))
        seq, tag = (0xffffffff,0xffffffff) if j == 1 else (j, (j*0x81ef71)&0xffffffff)
        assert call("echo_start",now,seq,tag) == 1
        assert not call("echo_start",now,0,0)
        transfer()
        assert word(c,remote) == j
        assert not call("echo_poll",now+1,out)
        lab.wake(VERSION if j%2 else BUFFERS)
        assert word(c,remote+96) == j and not word(c,remote+104)
        assert c.mem_read(remote-4,100) == h.mem_read(remote-4,100)
        assert c.mem_read(remote+192,4) == h.mem_read(remote+192,4)
        h.mem_write(remote+96,bytes(c.mem_read(remote+96,32)))
        assert call("echo_poll",now+(215 if j==1 else 2),out) == mode
        packet_bytes = bytes(h.mem_read(out,4)) + pack("<II",seq,tag)
        assert packet_bytes[:2] == b"\x08\0" and raw(packet_bytes,">") % 65535 == 0
    assert word(h,sym["completed"]) == 112 and word(h,sym["delayed_replies"]) == 1
    assert h.mem_read(0x30100400,284) == b"\2"+payload[:283]
    def checksum(blob):
        n = raw(blob,">")
        while n >> 16:
            n = (n & 65535) + (n >> 16)
        return 65535 - n

    def datagram(t, verb, nonce, seq, val, verdict, total, addr=1, port=42000,
                 local=42424, fault=None, tail=b""):
        dst = 0xcf4d2a0a
        n = 44+len(tail)
        pseudo = pack("<II",addr,dst) + pack(">HH",17,n-20)
        pkt = pack(">4H",port,local,23 if fault == "length" else n-20,0)
        pkt += pack("<4I",verb,nonce,seq,val)+tail
        check = checksum(pseudo+pkt) or 65535
        if fault == "checksum":
            check ^= 1
        if fault != "absent":
            pkt = pkt[:6]+pack(">H",check)+pkt[8:]
        if fault == "ip":
            dst ^= 1
        flags = {"mf":8192,"offset":1,"reserved":32768}.get(fault,16384)
        hdr = pack(">BBHHHBBH",0x46 if fault=="ihl" else 0x45,3,n+(fault=="total"),
                   7,flags,0 if fault=="ttl" else 51,6 if fault=="proto" else 17,0)
        hdr += pack("<II",addr,dst)
        hdr = hdr[:10]+pack(">H",checksum(hdr) ^ (fault=="header"))+hdr[12:]
        q = pack("<II",addr,dst ^ (fault=="dest"))+(hdr+pkt).ljust(144,b"\0")+pack("<I",n)
        h.mem_write(out+64,q+bytes(4))
        call("lane_submit",t,out+64)
        assert word(h,sym["pending_mode"]) == 4 and word(h,remote+36) == n
        assert not call("echo_start",t,1,1)
        transfer()
        if fault in ("short","long"):
            c.mem_write(remote+36,pack("<I",43 if fault=="short" else 145))
        before = bytes(c.mem_read(0x10048000,768))
        lab.wake(BUFFERS)
        h.mem_write(remote+40,bytes(c.mem_read(remote+40,152)))
        assert call("echo_poll",t+1,out) == 4
        if fault:
            assert word(h,out) == 2 and before == c.mem_read(0x10048000,768),fault
            return
        assert not word(h,out)
        if nonce >> 31:
            n,tail = 44,b""
            pseudo = pseudo[:8]+pack(">HH",17,24)
        full = bytes(h.mem_read(remote+40,56)+h.mem_read(remote+104,88))[:n]
        assert full[:10] == pack(">BBHHHBB",0x45,0,n,0,16384,64,17)
        assert full[12:20] == pack("<II",dst,addr) and checksum(full[:20]) == 0
        reply = full[20:]
        assert reply[:6] == pack(">3H",local,port,n-20)
        assert reply[8:] == pack("<4I",verdict,nonce,seq,total)+tail
        assert reply[6:8] != bytes(2)
        assert not checksum(pack("<II",dst,addr)+pseudo[8:]+reply)
        for mode in (0,1):
            h.mem_write(out+64,q+pack("<I",mode))
            assert call("lane_build",out+64,0,out+256) == 1
            assert h.mem_read(out+256,n) == full
        return reply

    datagram(0xfffffff0,2,7,1,5,0,0)
    datagram(0xfffffff1,1,7,0,0,1,0)
    datagram(0xfffffff2,1,7,0,0,2,0)
    datagram(1,2,7,1,5,0,0,port=42001)
    datagram(2,2,7,1,5,0,0,addr=2)
    datagram(3,2,8,1,5,0,0)
    datagram(4,2,7,2,5,0,0)
    datagram(5,2,7,1,0xffffffff,1,0xffffffff)
    datagram(6,2,7,1,0xffffffff,2,0xffffffff)
    datagram(7,2,7,1,4,0,0)
    datagram(8,2,7,2,2,1,1)
    datagram(9,3,7,3,0,1,1)
    datagram(10,3,7,3,0,2,1)
    datagram(11,2,7,4,1,0,0)
    datagram(12,1,8,0,0,1,0)
    datagram(10012,2,8,1,4,0,0)
    datagram(10013,1,9,0,0,1,0)
    h.mem_write(sym["lane_epoch"],pack("<I",1))
    datagram(10014,2,9,1,4,0,0)
    datagram(10015,1,10,0,0,1,0)
    assert word(h,sym["completed"]) == 131
    print("19 UDP transitions, tuple, nonce, ordering, retries, sum wrap, expiry and link epoch OK")
    h.mem_write(sym["lane_epoch"],pack("<I",2))
    for i in range(4):
        datagram(10020,1,44,0,0,1,0,port=42011+i%2,local=42424+i//2)
    datagram(10021,1,45,0,0,0,0,port=42013)
    for i in range(4):
        datagram(10022,2,44,1,i+1,1,i+1,port=42011+i%2,local=42424+i//2)
    datagram(10023,3,44,2,0,1,1,port=42011)
    datagram(10024,1,45,0,0,1,0,port=42013)
    datagram(10025,2,44,3,1,0,0,port=42011)
    datagram(10026,2,44,2,8,1,11,port=42011,local=42425)
    datagram(10027,2,44,2,7,1,9,port=42012)
    assert word(h,sym["completed"]) == 145
    print("Four independent sessions, capacity, close, reuse and cross-port routing OK")
    for kind in ("checksum","length","absent","ip","port","source"):
        datagram(10029,2,44,3,7,0,0,port=0 if kind=="source" else 42011,
                 local=123 if kind=="port" else 42425,fault=kind)
    datagram(10030,2,44,3,7,1,18,port=42011,local=42425)
    # Force an outgoing checksum of zero before UDP's all-ones mapping.
    h.mem_write(sym["lane_epoch"],pack("<I",3))
    pseudo = pack("<II",0xcf4d2a0a,1)+pack(">HH",17,24)
    empty = pack(">4H",42424,42000,24,0)+pack("<4I",1,0,0,0)
    nonce = int.from_bytes(pack(">H",checksum(pseudo+empty)),"little")
    assert datagram(10031,1,nonce,0,0,1,0)[6:8] == b"\xff\xff"
    print("UDP wire: malformed checksums, lengths, ports, pseudo-header, state preservation and negative zero OK")
    for kind in ("ihl","header","total","ttl","proto","mf","offset","reserved","dest","short","long"):
        datagram(10032,2,nonce,1,1,0,0,fault=kind)
    for j in range(37):
        datagram(10033+j,2,nonce,j+1,1,1,j+1,tail=bytes(range(j)))
    datagram(10072,2,nonce,37,1,2,37,tail=bytes(range(36)))
    datagram(10073,2,nonce,37,1,0,0,tail=bytes(36))
    datagram(10074,2,nonce,37,1,0,0,tail=bytes(range(35)))
    print("IPv4: 37 wire lengths, altered retry, IP faults and mailbox bounds OK")
    for short in (0,1):
        token = 678+(short << 31)
        h.mem_write(sym["lane_epoch"],pack("<I",4+short))
        for j in range(101):
            datagram(11000+j,2 if j else 1,token,j,1,1,j,tail=bytes(range(j)))
        datagram(11101,2,token,100,1,0,0,tail=bytes(100))
    print("101 lengths, full and compact, 144 byte maximum and altered retries OK")
    for fault in ("timeout","cancel","guard","status"):
        for name in ("expired","errors_icmp"):
            h.mem_write(sym[name],bytes(4))
        h.mem_write(remote-4,pack("<I",0x89abcdef))
        assert call("echo_start",0xfffffff0,5,6)
        transfer()
        if fault == "cancel":
            call("echo_cancel")
        if fault == "guard":
            h.mem_write(remote-4,bytes(4))
        if fault == "status":
            c.mem_write(remote+36,pack("<I",9))
            lab.wake(BUFFERS)
            h.mem_write(remote+96,bytes(c.mem_read(remote+96,32)))
        assert call("echo_poll",84 if fault == "timeout" else 1,out) == 0xffffffff
        lab.wake(VERSION)
        h.mem_write(remote+96,bytes(c.mem_read(remote+96,32)))
        assert not call("echo_start",86,1,1)
        assert word(h,sym["completed"]) == 408
    print("112 ICMP headers, busy H4, timeout across wrap, cancel, guard, bad size and late result OK")


def stack_trial():
    lab = Lab(False, observe=setup)
    c = lab.cm
    base = 0x30100520
    src, dst = bytes.fromhex("0a2a4d01"), bytes.fromhex("0a2a4dcf")
    counter = 0
    now = 500
    c.mem_write(base+4,pack("<I",0x31435052)+src+dst+pack("<I",19))
    local=bytes.fromhex("020102030405")
    peer=bytes.fromhex("020506070809")
    rx=bytearray()
    def rpc(kind,b=b"",off=0):
        nonlocal counter
        counter+=1
        c.mem_write(base+8,pack("<6I",off,0,19,now,0x372bc019+counter,kind))
        c.mem_write(base+32,pack("<II",0x25,len(b)))
        c.mem_write(base+40,b[:56])
        c.mem_write(base+104,b[56:])
        c.mem_write(base,pack("<I",counter))
        lab.wake(BUFFERS if counter%2 else VERSION)
        assert word(c,base+96)==counter
        result=word(c,base+100)
        assert result!=1,(kind,counter)
        n=result&255
        data=bytes(c.mem_read(base+40,56)+c.mem_read(base+104,88))[:n]
        out=[]
        if result&1024:
            out.append(data)
        else:
            rx.extend(data)
            if result&512:
                h={0:15,2:3,3:9,4:9}[rx[0]]
                out.append(bytes(rx[h-2:]))
                rx.clear()
        if result&256:
            out.extend(rpc(0))
        return out

    def frame(b):
        out=[]
        for i in range(0,len(b),144):
            out+=rpc(2 if i+144<len(b) else 3,b[i:i+144],i)
        return out

    def step(pkt=b""):
        out=frame(b"\x02\x08\0"+pkt) if pkt else rpc(0)
        result=[]
        for eth in out:
            if eth[:2]!=b"\x08\0": continue
            ip=eth[2:]
            assert ip[12:20]==dst+src and not check(ip[:20]),ip.hex()
            proto=ip[9]
            assert not check((b"" if proto==1 else dst+src+pack(">HH",proto,len(ip)-20))+ip[20:])
            result.append(ip)
        return result

    def check(b):
        s = raw(b,">")
        while s>65535:
            s = (s&65535)+(s>>16)
        return 65535-s

    def packet(proto,body):
        h = pack(">BBHHHBBH",69,0,len(body)+20,1,0,64,proto,0)+src+dst
        off = {1:2,6:16,17:6}[proto]
        pseudo = b"" if proto==1 else src+dst+pack(">HH",proto,len(body))
        return h[:10]+pack(">H",check(h))+h[12:]+body[:off]+pack(">H",check(pseudo+body))+body[off+2:]

    def tcp(seq,ack,flags,body=b""):
        return packet(6,pack(">HHIIBBHHH",40400,42426,seq,ack,80,flags,1024,0,0)+body)

    def control(kind,b,link=1):
        nonlocal counter
        counter+=1
        c.mem_write(base+16,pack("<6I",link,now,0,kind,0x26,len(b)))
        c.mem_write(base+40,b[:56])
        c.mem_write(base+104,b[56:])
        c.mem_write(base,pack("<I",counter))
        lab.wake(BUFFERS)
        assert word(c,base+96)==counter
        r=word(c,base+100)
        return r&255,bytes(c.mem_read(base+40,min(7,r>>8)))
    ids=bytes.fromhex("11161115")
    assert control(5,ids)==(1,b"\x01\x01\x02"+ids)
    assert control(6,b"\x02\0\0")[0]==2
    assert control(7,b"\x02\0\0")[0]==0
    assert control(6,bytes.fromhex("03000408000806"))==(5,bytes.fromhex("01040000"))
    assert control(7,bytes.fromhex("03000408060800"))==(1,bytes.fromhex("01040002"))
    assert control(7,bytes.fromhex("05000c")+bytes(6)+b"\xff"*6)[0]==6
    assert control(6,b"\x05\x00\x6c"+bytes(108))[1]==bytes.fromhex("01060003")
    assert control(6,b"\x77")== (1,b"\x01\0\x77")
    assert control(6,b"\x01\x02\x11\x15\x11\x16")[1]==bytes.fromhex("01020000")
    discover,=rpc(1,local+peer)
    assert discover[22:26]==pack(">HH",68,67),discover.hex()
    def lease(kind):
        boot=bytes([2,1,6,0])+discover[34:38]+bytes(8)+dst+src+bytes(4)+local+bytes(202)
        opts=bytes.fromhex("638253633501")+bytes([kind,54,4])+src+bytes([1,4,255,255,255,0,3,4])+src+bytes([6,4])+src+bytes([51,4,0,0,14,16,255])
        body=(boot+opts).ljust(300,b"\0")
        return frame(b"\x00"+local+peer+b"\x08\0"+packet(17,pack(">4H",67,68,len(body)+8,0)+body))
    request=lease(2)
    assert request and b"\x35\x01\x03" in request[0],request
    lease(5)
    for j in range(100):
        if word(c,base+28): break
        now+=125
        rpc(0)
    assert word(c,base+28) and c.mem_read(base+12,4)==dst
    assert word(c,base+36)==1, "long lease eligible for bounded ARM handoff"
    arp=bytes.fromhex("0001080006040002")+peer+src+local+dst
    question=bytes.fromhex("123401000001000000000000047669746104746573740000010001")
    ping=packet(1,b"\x08\0\0\0M4\0\x01odd")
    first=step(packet(17,pack(">4H",44001,42427,35,0)+question))
    second=step(ping)
    third=step(ping)
    delayed=frame(b"\x03"+peer+b"\x08\x06"+arp)
    protocols=[x[11] for x in delayed if x[:2]==b"\x08\0"]
    print("Cold ARP: released protocols", protocols)
    assert protocols==[17,1,1],protocols
    def call(op,body=b"",addr=0,port=0):
        return rpc(4,pack("<4I",op,0,addr,port)+body.ljust(128,b"\0"))
    def state(b): return unpack("<I",b[:4])[0]
    status,query=call(1,b"example.com")
    assert state(status)==1 and query[24:26]==b"\0\x35",query.hex()
    ans=query[30:32]+bytes.fromhex("81800001000100000000")+query[42:]+bytes.fromhex("c00c0001000100000005000401020304")
    frame(b"\x04"+local+b"\x08\0"+packet(17,pack(">H",53)+query[22:24]+pack(">HH",len(ans)+8,0)+ans))
    resolved,=call(7)
    assert state(resolved)==2 and resolved[8:12]==bytes([1,2,3,4])
    call(6)
    status,=call(3,addr=int.from_bytes(src,"little"),port=8080)
    assert state(status)==2
    status,wire=call(4,b"hello",5)
    assert wire[-5:]==b"hello"
    step(packet(17,pack(">4H",8080,43000,13,0)+b"hello"))
    r,=call(5)
    assert r[16:21]==b"hello"
    call(6)
    print("BNEP four formats, chunked DHCP/ACD, external DNS and UDP client OK")
    syn = tcp(100,0,2)
    assert not step(syn[:-1]+b"\x01")
    reply, = step(syn)
    assert reply[33]&18 == 18 and unpack(">I",reply[28:32])[0]==101
    ack = unpack(">I",reply[24:28])[0]+1
    assert not step(tcp(101,ack,16))
    body = bytes(range(256))
    data, = step(tcp(101,ack,24,body))
    assert data[40:] == body
    query = bytes.fromhex("123401000001000000000000047669746104746573740000010001")
    dns, = step(packet(17,pack(">4H",44001,42427,35,0)+query))
    assert dns[28:32] == bytes.fromhex("12348500") and dns[-4:] == dst
    pong, = step(packet(1,b"\x08\0\0\0M4\0\x01odd"))
    assert pong[20]==0 and pong[24:]==b"M4\0\x01odd"
    for i in range(20):
        now += 250
        retry = step()
        if retry: break
    assert retry and retry[0][40:] == body
    fin = step(tcp(357,ack+256,17))
    assert any(p[33]&1 for p in fin)
    step(tcp(358,ack+257,16))
    c.mem_write(base+16,pack("<I",20))
    c.mem_write(base+36,bytes(4))
    c.mem_write(base,pack("<I",counter+1))
    lab.wake(VERSION)
    assert word(c,base+100)==1
    counter+=1
    assert control(6,b"\0\1")[0]==4
    assert control(5,ids,2)[0]==1
    assert control(6,b"\x02\0\4",2)[0]==3
    assert control(5,ids,3)[0]==1
    assert control(6,b"\x02\0\0",3)[0]==2
    assert control(6,b"\0\1",1)[0]==0
    again,=rpc(1,local+peer)
    assert again[22:26]==pack(">HH",68,67)
    assert not word(c,base+28) and not word(c,base+12)
    print("BNEP setup, refusals, filters, stale controls, complete stack reset and DHCP restart OK")
    print("CM4 lwIP TCP handshake, 256-byte echo, loss/retransmit, FIN, DNS, ICMP, HCI and epoch fence OK")


stack_trial()
rpc_trial()
prefixes()
for m in range(3):
    trial(m, 0)
trial(2, 1)
trial(2, 0, True)
for split in (2, 3, 4, 5):
    trial(2, 0, split=split)
trial(2, 0, mixed=True)
trial(1, 0, split=100)
trial(2, 0, split=100)
trial(2, 0, split=100, replay=True)
print("PASSED")
