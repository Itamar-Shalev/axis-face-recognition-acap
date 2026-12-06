# Contributing

Keep changes small and describe the problem, the resulting behavior, and the
checks performed. Open a branch and pull request for changes after the initial
repository import.

Before proposing a change:

1. Run the portable checks described in the README.
2. If you change device integration, build the EAP with SDK 13 and test on the
   documented target camera. State when hardware testing has not been performed.
3. Keep photos, face embeddings, camera addresses, credentials, OAK values, and
   Developer Mode packages outside the repository.
4. Keep original upstream licenses and notices intact.

Performance claims should include camera model, AXIS OS, input resolution,
number of visible faces, other running applications, and measured latency.
Avoid equating the requested capture frame rate with completed inference FPS.
