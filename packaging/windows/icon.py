"""icon.py in.svg out.ico : renders the icon with ImageMagick."""
import subprocess, sys
subprocess.run(['magick', '-background', 'none', '-density', '192', sys.argv[1], '-define', 'icon:auto-resize=256,64,48,32,16', sys.argv[2]], check=True)
