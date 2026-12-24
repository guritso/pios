"""Test-only ARM926 CP15 exception metadata adapter for Unicorn.
UC_HOOK_INTR prevents its ARM exception transition from populating IFSR,
DFSR and FAR. Recover the direct fault from the faulting PC/instruction and
the actual guest L2 PTE. Unknown instruction types fail closed. No kernel
image or trap code is modified by this adapter, and real hardware must
provide its own CP15 registers. Supported: classic ARM/Thumb single loads
and stores (used in these probes, plus load-multiple when unambiguous).
"""
from arm import Vita
import unicorn.arm_const as a
import struct
REG=[getattr(a,'UC_ARM_REG_R'+str(i)) for i in range(13)]+[a.UC_ARM_REG_SP,a.UC_ARM_REG_LR,a.UC_ARM_REG_PC]
class PageFaultVita(Vita):
    pf=0
    df=0
    unknown=0
    @property
    def fix_count(self):return self.pf+self.df
    def pte(self,cpu,va):
        if not 0x400000<=va<0x800000:return None
        ttbr=cpu.cpr_read(15,0,2,0,0,0,False)
        l1=int.from_bytes(cpu.mem_read((ttbr&~0x3fff)+(va>>20)*4,4),'little')
        return int.from_bytes(cpu.mem_read((l1&~0x3ff)+((va>>12)&255)*4,4),'little') if l1&3==1 else None
    def decode(self,cpu,pc,cpsr):
        thumb=cpsr&32
        def reg(n):return cpu.reg_read(REG[n]) if n<15 else pc+(4 if thumb else 8)
        pte=self.pte(cpu,pc)
        if not pte:return []
        phys=(pte&~4095)|(pc&4095)
        op=int.from_bytes(cpu.mem_read(phys,2 if thumb else 4),'little')
        va=[]
        if thumb:
            if (op&0xf000)==0x5000: # reg offset
                va=[reg((op>>3)&7)+reg((op>>6)&7)]
            elif (op&0xe000)==0x6000: # word/byte immediate
                va=[reg((op>>3)&7)+((op>>6)&31)*(1 if op&0x1000 else 4)]
            elif (op&0xf000)==0x8000: # halfword immediate
                va=[reg((op>>3)&7)+((op>>6)&31)*2]
            elif (op&0xf000)==0x9000: # SP relative
                va=[reg(13)+(op&255)*4]
            elif (op&0xf800)==0x4800: # PC relative
                va=[((pc+4)&~3)+(op&255)*4]
            elif (op&0xf000)==0xc000: # ldm/stm
                n=(op&255).bit_count();va=[reg((op>>8)&7)+4*i for i in range(n)]
            elif (op&0xf600)==0xb400: # push/pop
                n=(op&511).bit_count()
                start=reg(13)-(0 if op&0x0800 else n*4);va=[start+4*i for i in range(n)]
        else:
            rn=(op>>16)&15
            if (op&0x0c000000)==0x04000000: # word/byte single
                off=op&4095
                if op&1<<25:
                    off=reg(op&15)
                    kind=(op>>5)&3; shift=(op>>7)&31
                    if op&16: return []
                    if kind==0:off=off<<shift
                    elif kind==1:off=off>>(shift or 32)
                    elif kind==2:
                        off=(off if off<2**31 else off-2**32)>>(shift or 32)
                    elif shift:off=(off>>shift)|(off<<(32-shift))
                    else:off=(off>>1)|(((cpsr>>29)&1)<<31)
                    off&=0xffffffff
                va=[reg(rn)+(off if op&1<<23 else -off) if op&1<<24 else reg(rn)]
            elif (op&0x0e000090)==0x00000090 and op&0x60: # halfword/signed
                off=((op>>8)&15)*16+(op&15) if op&1<<22 else reg(op&15)
                va=[reg(rn)+(off if op&1<<23 else -off) if op&1<<24 else reg(rn)]
            elif (op&0x0e000000)==0x08000000: # LDM/STM
                n=(op&0xffff).bit_count();start=reg(rn)
                if not op&1<<23:start-=4*n
                if bool(op&1<<23)==bool(op&1<<24):start+=4
                va=[start+4*i for i in range(n)]
        return [x&0xffffffff for x in va]
    def on_intr(self,cpu,intno,user):
        cpsr=cpu.reg_read(a.UC_ARM_REG_CPSR)
        if intno in (3,4) and cpsr&31==16:
            pc=cpu.reg_read(a.UC_ARM_REG_PC)
            va=None
            if intno==3:
                if self.pte(cpu,pc)==0:va=pc
            else:
                missing=[addr for addr in self.decode(cpu,pc,cpsr) if self.pte(cpu,addr)==0]
                pages={x&~4095 for x in missing}
                if len(pages)==1:va=missing[0]
            cpu.cpr_write(15,0,5,0,int(intno==3),0,False,7 if va is not None else 0)
            if intno==4:cpu.cpr_write(15,0,6,0,0,0,False,va or 0)
            if va is not None:
                if intno==3:self.pf+=1
                else:self.df+=1
            else:
                self.unknown+=1
                print('unclassified emulated fault',intno,hex(pc),'candidate addresses',self.decode(cpu,pc,cpsr),flush=True)
        super().on_intr(cpu,intno,user)
