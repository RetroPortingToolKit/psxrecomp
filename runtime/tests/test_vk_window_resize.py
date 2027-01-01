"""Run the production Vulkan acquire and swapchain functions while the window changes size."""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_vk_present_semaphore_lifetime import function


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--cc', required=True)
    parser.add_argument('--vulkan-include', required=True)
    parser.add_argument('--source', type=Path)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[2]
    source = (args.source or root / 'runtime/src/gpu_vk_renderer.c').read_text(encoding='utf-8')
    names = ('destroy_swapchain', 'window_pixel_size', 'window_resized', 'create_swapchain', 'acquire_present')
    bodies = [function(source, name) for name in names]
    frames = re.search(r'#define VK_FRAMES\s+\d+', source).group(0)
    with tempfile.TemporaryDirectory(prefix='psx-vk-resize-') as temporary:
        work = Path(temporary)
        (work / 'resize_declarations.inc').write_text(frames + '\n', encoding='utf-8')
        (work / 'resize_functions.inc').write_text('\n'.join(b for b in bodies if b), encoding='utf-8')
        executable = work / 'resize.exe'
        subprocess.run([args.cc, '-std=c11', '-O2', '-UNDEBUG', '-I', str(work), '-I', args.vulkan_include,
                        '-I', str(root / 'external/shared-cores/recomp-vulkan-core/include'),
                        str(Path(__file__).with_suffix('.c')), '-o', str(executable)], check=True)
        sys.exit(subprocess.run([str(executable)]).returncode)


if __name__ == '__main__':
    main()
