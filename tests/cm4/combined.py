from bench import *
import ipaddress

def check(command,expected):
    text=remote(command)
    assert expected in text, (command,text)
    return text.strip()

def resolve():
    addr=remote("bt resolve example.com").strip()
    return ipaddress.IPv4Address(addr)

if __name__=="__main__":
    remote("bt status")
    initial=check("bt regs","next=1")
    assert "f=0" in initial and "tx=0 " not in initial,initial
    run([(resolve,),(dns,3),(icmp,3),(tcp,6)])
    check("bt regs","next=2")
    run([(http,)])
    run([(check,"bt tcp 8080","CM4 HTTP 200"),(check,"bt udp 53","CM4 UDP DNS OK")])
    run([(http,),(tcp,12),(icmp,12),(dns,12),(exercise,0x80000611,True)])
    run([(http,),(tcp,12,True),(icmp,8),(dns,4),(exercise,0x80000612,True)])
    remote("ping example.com")
    remote("bt stats")
    remote("bt regs")
