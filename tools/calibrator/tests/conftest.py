import sys
from pathlib import Path

# The app imports its modules by plain name (protocol, store, ...).
sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
