"""Recreate verified VU1 microcode images from a locally imported PAL disc."""
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "desktop"))
from pal_vu1 import main


if __name__ == "__main__":
    main()
