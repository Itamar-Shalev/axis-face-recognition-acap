# Portable checks

Run from the repository root:

```bash
python3 -m unittest discover -s tests -p 'test_*.py' -v
g++ -std=c++17 -Wall -Wextra -Werror -Iapp tests/test_detection_utils.cpp -o /tmp/test_detection_utils
/tmp/test_detection_utils
g++ -std=c++17 -Wall -Wextra -Werror -Iapp tests/test_identity_decision.cpp -o /tmp/test_identity_decision
/tmp/test_identity_decision
```

The Python suite covers gallery validation, enrollment persistence and build
input handling. Its OpenCV interoperability check runs when OpenCV is installed.
The C++ suites cover configuration, box geometry and identity decisions.

These checks do not execute the AXIS runtime. SDK compilation and camera
validation are tracked separately in [VALIDATION.md](../docs/VALIDATION.md).
