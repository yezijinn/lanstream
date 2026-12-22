"""Windows negative configuration tests. No destination or valid capture target."""
import subprocess
import tempfile
from pathlib import Path

def main():
    exe = Path(__file__).resolve().parents[1] / 'bin' / 'LanStream.exe'
    conflicts = ('dxjp_copy_overlap', 'dxjp_mapped_readback', 'dxgi_fence',
                 'dxgi_early_release', 'dxgi_perf_cores', 'dxgi_gpu_yield',
                 'dxgi_merge_guard', 'dxgi_pointer_predict')
    cases = [(0, f'{k}=1', 'WGC 与当前 DXGI') for k in conflicts]
    cases += [(0, 'dxgi_fine_timer=1', 'DXGI 高刷')]
    cases += [(0, 'dxgi_inline_submit=1', '精简驱动线程')]
    cases += [(mode, '', '窗口采集需要') for mode in (3, 4)]
    cases += [(0, k + '=123', '指定窗口时需') for k in ('capture_pid', 'capture_window')]
    with tempfile.TemporaryDirectory() as tmp:
        ini = Path(tmp) / 'test.ini'
        for mode, extra, message in cases:
            ini.write_text('[Sender]\nprotocol=udp\nudp_dxjp=1\ndxjp_screen_wgc=1\n'
                           f'capture_mode={mode}\n{extra}\n', encoding='ascii')
            proc = subprocess.run([str(exe), '--engine', 'sender', '--config', str(ini)],
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                  cwd=tmp, creationflags=subprocess.CREATE_NO_WINDOW, timeout=5)
            output = proc.stdout.decode('utf8', errors='replace')
            if proc.returncode == 0 or message not in output:
                raise AssertionError((mode, extra, proc.returncode, output))
    print(f'{len(cases)} capture option guards passed')

if __name__ == '__main__':
    main()
