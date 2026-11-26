#!/usr/bin/env python3
"""Exercise mapped native inputs without weakening retail PS-X EXE checks."""
import argparse
import os
from pathlib import Path
import struct
import subprocess
import tempfile

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--recompiler', required=True)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[2]
    profile = root/'bios/OpenBIOS.toml'
    payload = struct.pack('<3I',0x24020007,0x03e00008,0)
    with tempfile.TemporaryDirectory() as td:
        work=Path(td)
        raw=work/'code.bin'
        raw.write_bytes(payload)
        sequence=0
        def run(path, extra, *, explicit_profile=True):
            nonlocal sequence
            sequence+=1
            out=work/f'out-{sequence}'
            argv=[args.recompiler,str(path),'--out-dir',str(out),'--overlay']+extra
            if explicit_profile: argv += ['--bios-profile',str(profile)]
            result=subprocess.run(argv,cwd=work,capture_output=True,text=True,
                                  env=dict(os.environ,PSX_CPS='1'))
            return result,out
        flags=['--raw-module-base','0x1fb80000','--raw-module-entry','0x1fb80000']
        good,out=run(raw,flags)
        assert good.returncode==0,good.stdout+good.stderr
        assert 'raw native module' in good.stdout
        generated='\n'.join(p.read_text(encoding='utf8') for p in out.glob('*_full.c'))
        assert 'func_1FB80000' in generated
        assert list(out.glob('*_full.ranges'))
        # An unrelated callable root splits the walk before a branch's shared
        # return tail. CPS returns to that tail, so it needs a real dispatch
        # entry even though it has neither a prologue nor an explicit seed.
        branch_seeds=work/'split-seeds.txt'
        branch_seeds.write_text('0x1fb80010\n',encoding='utf8')
        for transfer in (0x10800007,0x08000000|((0x1fb80020>>2)&0x3ffffff)):
            split=bytearray(0x2c)
            for offset,word in ((0,transfer),(8,0x03e00008),(0x10,0x03e00008),
                                (0x20,0x24020007),(0x24,0x03e00008)):
                struct.pack_into('<I',split,offset,word)
            split_image=work/'split.bin'
            split_image.write_bytes(split)
            result,split_out=run(split_image,flags+['--seeds',str(branch_seeds)])
            assert result.returncode==0,result.stdout+result.stderr
            split_source='\n'.join(p.read_text(encoding='utf8') for p in split_out.glob('*_full.c'))
            assert 'void func_1FB80020(' in split_source,'Escaping CPS destination was not published'
        # A reachable resume fragment branches BACK into a non-leader word
        # already owned by another root. Its source need not be inside that
        # destination host; this still needs a byte-guarded alias entry.
        resume_seeds = work/'resume-seeds.txt'
        resume_seeds.write_text('dispatch_root 0x1fb80020\n', encoding='utf8')
        resume = bytearray(0x60)
        for offset, word in ((0,0x27BDFFF0),(4,0x24020001),
                             (0xC,0x3C088001),(0x10,0x01000008),
                             (0x20,0x1440FFFA),(0x28,0x03E00008)):
            struct.pack_into('<I', resume, offset, word)
        resume_image = work/'resume.bin'
        def has_resume(image, seeds=resume_seeds):
            resume_image.write_bytes(image)
            result, output = run(resume_image, flags+['--seeds',str(seeds)])
            assert result.returncode == 0, result.stdout+result.stderr
            source = '\n'.join(p.read_text(encoding='utf8') for p in output.glob('*_full.c'))
            assert 'void func_1FB80008(' not in source, 'An unreferenced instruction became callable'
            return 'void func_1FB8000C(' in source
        assert has_resume(resume), 'Reachable cross-root backward interior was not published'
        # Never make a branch delay slot a new leader.
        delay = bytearray(resume)
        struct.pack_into('<I', delay, 8, 0x01000008)
        assert not has_resume(delay), 'Delay-slot interior became a callable alias'
        # A raw opcode after the incoming fragment's return is not evidence.
        dead = bytearray(resume)
        struct.pack_into('<I', dead, 0x20, 0x03E00008)
        struct.pack_into('<I', dead, 0x28, 0x1440FFF8)
        assert not has_resume(dead), 'Unreachable branch manufactured an alias'
        producer_seeds = work/'producer-resume-seeds.txt'
        producer_seeds.write_text('dispatch_root 0x1fb80020\n'
            'producer_range 0x1fb80000 0x1fb80020\n'
            'producer_range 0x1fb80020 0x1fb80060\n', encoding='utf8')
        assert not has_resume(resume, producer_seeds), 'Cross-producer interior was exported'
        guarded,_=run(raw,flags+['--raw-module-guard-bytes','4'])
        assert guarded.returncode==0,guarded.stdout+guarded.stderr
        assert '0x1FB80008' in guarded.stdout and 'Analysis End:' in guarded.stdout
        for base,entry,extra in [
            ('0x20000000','0x20000000',[]),
            ('0xc0000000','0xc0000000',[]),
            ('0x1fb80000','0xbfb80000',[]),
            ('0x1ffffffc','0x1ffffffc',[]),
            ('0x1fb80000','0x1fb8000c',[]),
            ('0x1fb80000','0x1fb80000',['--raw-module-guard-bytes','12']),
        ]:
            bad,_=run(raw,['--raw-module-base',base,'--raw-module-entry',entry]+extra)
            assert bad.returncode!=0,(base,entry,bad.stdout,bad.stderr)
        missing,_=run(raw,flags,explicit_profile=False)
        assert missing.returncode!=0 and 'explicit --bios-profile' in missing.stderr
        # A retail EXE remains RAM-only, even with the same explicit profile.
        def executable(base):
            header=bytearray(2048)
            header[:8]=b'PS-X EXE'
            struct.pack_into('<4I',header,0x10,base,0,base,len(payload))
            return bytes(header)+payload
        retail=work/'retail.psx'
        retail.write_bytes(executable(0x1fb80000))
        rejected,_=run(retail,[])
        assert rejected.returncode!=0 and 'Invalid load address' in rejected.stderr
        retail.write_bytes(executable(0x80010000))
        accepted,_=run(retail,[])
        assert accepted.returncode==0,accepted.stdout+accepted.stderr
        for option in ('--bios-profile','--bios-profile='):
            invalid,_=run(retail,[option],explicit_profile=False)
            assert invalid.returncode!=0 and 'requires a value' in invalid.stderr
    print('Raw mapped modules, segment/bounds/guard rejection and unchanged retail EXE validation: PASS')
    return 0

if __name__=='__main__':
    raise SystemExit(main())
