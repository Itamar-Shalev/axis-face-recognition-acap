# Development tools

Run these tools from the repository root with Python 3.10 or newer.

| Script | Purpose |
| --- | --- |
| `fetch_model.py` | Download and verify the pinned public models |
| `build.py` | Build an unsigned ARM64 EAP using Docker and a Developer Mode vendor ID |
| `enroll.py` | Create private identity templates from local reference photos |
| `deploy_gallery.py` | Upload a validated gallery using the application's SSH account |

Enrollment requires the packages in `requirements-enroll.txt`. The other scripts
use Python's standard library and their documented external tools.

See [the setup guide](../docs/SETUP_WINDOWS.md) for the complete sequence.
Private photos and `gallery.json` remain outside the public source and EAP.
