from contextlib import redirect_stdout
from io import StringIO
import sys
sys.path.insert(0,"tools")
from vita_probe import Survey

def reject(action):
    try:
        action()
    except RuntimeError:
        return
    raise AssertionError('Invalid survey accepted')

s=Survey()
reject(s.report)
reject(lambda:s.accept(b'FM request=87500 actual=0 status=00 rc=-4'))
for k in range(87500,108001,100):
    line=f'FM request={k} actual={k} status=00000011 rc=0'.encode()
    s.accept(line)
    reject(lambda:s.accept(line))
out=StringIO()
with redirect_stdout(out):
    s.report()
assert '17..17' in out.getvalue()
print('FM console: complete and partial surveys, duplicate and failed samples OK')
