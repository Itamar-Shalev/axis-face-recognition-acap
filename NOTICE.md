# Third-party notices and provenance

This is a personal learning project by Itamar Shalev. It is not an official Axis
Communications product. AXIS and ARTPEC identify the target platform; no Axis logo
or product endorsement is implied.

## Project code

Original project code is MIT licensed; see [LICENSE](LICENSE).

## Axis development interfaces

The integration follows the public ACAP Native SDK and the official examples for
VDO capture, bounding boxes, and building OpenCV:

- [ACAP Native SDK documentation](https://developer.axis.com/acap/)
- [Axis ACAP examples](https://github.com/AxisCommunications/acap-native-sdk-examples)
- [OpenCV example](https://github.com/AxisCommunications/acap-native-sdk-examples/tree/main/using-opencv)
- [VDO example](https://github.com/AxisCommunications/acap-native-sdk-examples/tree/main/vdostream)
- [Bounding-box example](https://github.com/AxisCommunications/acap-native-sdk-examples/tree/main/bounding-box)

The Axis SDK and its runtime components remain under their respective terms.
Any upstream code copyright notices retained in source files must be preserved.

## OpenCV and pretrained models

| Component | Upstream | License |
| --- | --- | --- |
| OpenCV 4.14.0 | https://github.com/opencv/opencv | Apache-2.0, plus bundled third-party notices |
| YuNet 2023mar | https://github.com/opencv/opencv_zoo/tree/main/models/face_detection_yunet | MIT |
| SFace 2021dec | https://github.com/opencv/opencv_zoo/tree/main/models/face_recognition_sface | Apache-2.0 |

OpenCV source and model download revisions are pinned in the Dockerfile and model
fetcher. The package build includes model licenses and gathers OpenCV source
third-party notices into the package LICENSE. Package consumers should retain
the generated license file with the EAP.

An MIT license on this repository does not replace these third-party licenses.

## nlohmann/json

The vendored single header is nlohmann/json v3.12.0, commit
`55f93686c01528224f448c19128836e7df245f72`, under the MIT license.
Header SHA-256: `aaf127c04cb31c406e5b04a63f1ae89369fccde6d8fa7cdda1ed4f32dfc5de63`.
The complete notice is included in `app/third_party/nlohmann-JSON-LICENSE.txt`
and the built package's license bundle.

## HTTP, JPEG and trust data

The application uses the AXIS OS-provided libfcgi, libcurl, GLib and AXEvent APIs.
OpenCV imgcodecs is built with its bundled JPEG implementation; the Docker build
collects OpenCV third-party license files into the package notice. The build
includes the public CA certificate bundle from its Ubuntu ca-certificates package
for HTTPS verification when no camera system bundle is available. It contains
public trust certificates, never a camera certificate or private key.
