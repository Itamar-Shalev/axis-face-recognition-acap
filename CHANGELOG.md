# Changelog

## Unreleased

- Fix local enrollment of large close-up reference photos by limiting YuNet's
  detection image to a 640-pixel longest edge and mapping all box/landmark
  coordinates back to the larger SFace alignment image.
- Keep the enrollment detection threshold and single-face requirement; add
  synthetic regression coverage for resizing and coordinate mapping.
- This change affects the computer-side enrollment script. The installed
  version 0.1.0 camera EAP and gallery schema remain compatible.

## 0.1.0 — source preview

- Native C++ ACAP project targeting AXIS Q1728, ARTPEC-9/aarch64, AXIS OS 13.0.114.
- Local RGB frame capture, YuNet face detection, and SFace identity matching on CPU.
- Explicit `Unknown` results below the similarity threshold or for ambiguous matches.
- Private offline enrollment workflow and separate camera gallery deployment.
- Verified model downloads, Docker build tooling, and a manual GitHub Actions package build.
- Portable checks and an explicit hardware validation checklist.

This entry describes implemented source features. It does not assert that a
camera installation or an end-to-end performance test has passed.
