# SDK compatibility: AXIS OS 13.0.114 / ARTPEC-9 (aarch64).
# The SDK image itself is an amd64 cross-compilation environment.
FROM axisecp/acap-native-sdk:13.0.0-aarch64-ubuntu26.04

SHELL ["/bin/bash", "-o", "pipefail", "-c"]

# Verified OpenCV 4.14.0 release commit, rather than a moving branch.
ARG OPENCV_COMMIT=0654a42e19215ef25b1d367d822f3c630447e7c7
ARG BUILD_JOBS=2
ENV OPENCV_SOURCE=/opt/src/opencv
ENV OPENCV_BUILD=/opt/build/opencv

RUN apt-get update && \
    apt-get install -y --no-install-recommends cmake ca-certificates curl && \
    rm -rf /var/lib/apt/lists/*

RUN mkdir -p /opt/src/opencv /opt/build/opencv && \
    curl --fail --show-error --location --retry 3 \
      "https://github.com/opencv/opencv/archive/$OPENCV_COMMIT.tar.gz" \
      --output /opt/src/opencv.tar.gz && \
    tar -xzf /opt/src/opencv.tar.gz --strip-components=1 -C /opt/src/opencv && \
    rm /opt/src/opencv.tar.gz

# Follow Axis's OpenCV cross-compilation recipe. objdetect's transitive
# dependencies (calib3d/features2d/flann) are selected by OpenCV itself.
# Build protobuf internally for ONNX parsing. Keep runtime dependencies local.
RUN . /opt/axis/acapsdk/environment-setup* && \
    cmake -S "$OPENCV_SOURCE" -B "$OPENCV_BUILD" \
      -D CMAKE_BUILD_TYPE=Release \
      -D CMAKE_INSTALL_PREFIX="$SDKTARGETSYSROOT/usr" \
      -D CMAKE_CXX_COMPILER="${CXX%-g++*}-g++" \
      -D CMAKE_CXX_FLAGS="${CXX#*-g++}" \
      -D CMAKE_C_COMPILER="${CC%-gcc*}-gcc" \
      -D CMAKE_C_FLAGS="${CC#*-gcc}" \
      -D CMAKE_TOOLCHAIN_FILE="$OPENCV_SOURCE/platforms/linux/aarch64-gnu.toolchain.cmake" \
      -D CMAKE_INSTALL_RPATH='$ORIGIN' \
      -D CMAKE_BUILD_WITH_INSTALL_RPATH=ON \
      -D BUILD_SHARED_LIBS=ON \
      -D BUILD_LIST=core,imgproc,imgcodecs,dnn,objdetect \
      -D BUILD_TESTS=OFF -D BUILD_PERF_TESTS=OFF -D BUILD_EXAMPLES=OFF \
      -D BUILD_opencv_apps=OFF -D BUILD_DOCS=OFF \
      -D BUILD_JAVA=OFF -D BUILD_opencv_python2=OFF -D BUILD_opencv_python3=OFF \
      -D BUILD_PROTOBUF=ON -D PROTOBUF_UPDATE_FILES=OFF \
      -D BUILD_ZLIB=ON \
      -D WITH_JPEG=ON -D BUILD_JPEG=ON \
      -D WITH_PNG=OFF -D WITH_TIFF=OFF -D WITH_WEBP=OFF \
      -D WITH_AVIF=OFF -D WITH_JPEGXL=OFF \
      -D WITH_OPENCL=OFF -D WITH_OPENCLAMDBLAS=OFF -D WITH_OPENCLAMDFFT=OFF \
      -D WITH_CUDA=OFF -D OPENCV_DNN_CUDA=OFF -D OPENCV_DNN_OPENCL=OFF \
      -D OPENCV_DNN_TFLITE=OFF -D WITH_FLATBUFFERS=OFF \
      -D WITH_OPENVINO=OFF -D WITH_VULKAN=OFF -D WITH_WEBNN=OFF \
      -D WITH_TBB=OFF -D WITH_OPENMP=OFF -D WITH_ITT=OFF -D WITH_PTHREADS_PF=ON \
      -D WITH_GTK=OFF -D WITH_QT=OFF -D WITH_V4L=OFF \
      -D WITH_FFMPEG=OFF -D WITH_GSTREAMER=OFF \
      -D WITH_OPENEXR=OFF -D WITH_JASPER=OFF -D WITH_QUIRC=OFF \
      -D WITH_IPP=OFF -D WITH_LAPACK=OFF -D WITH_EIGEN=OFF \
      -D OPENCV_GENERATE_PKGCONFIG=ON && \
    cmake --build "$OPENCV_BUILD" --parallel "$BUILD_JOBS" && \
    cmake --install "$OPENCV_BUILD"

WORKDIR /opt/app
COPY app/ ./

RUN mkdir -p lib licenses certs && \
    cp -P "$OPENCV_BUILD"/lib/libopencv*.so* ./lib/ && \
    cp /etc/ssl/certs/ca-certificates.crt certs/ca-certificates.crt && \
    cp third_party/nlohmann-JSON-LICENSE.txt licenses/nlohmann-JSON-LICENSE.txt && \
    cat licenses/nlohmann-JSON-LICENSE.txt >> LICENSE && \
    cp "$OPENCV_SOURCE/LICENSE" licenses/OpenCV-LICENSE.txt && \
    while IFS= read -r -d '' notice; do \
      printf '\n\n--- %s ---\n' "${notice#$OPENCV_SOURCE/}" >> LICENSE; \
      cat "$notice" >> LICENSE; \
    done < <(find "$OPENCV_SOURCE/3rdparty" "$OPENCV_SOURCE/modules" -type f \
      \( -iname '*license*' -o -iname 'copying*' \) -print0) && \
    printf '\n\n--- OpenCV 4.14.0 ---\n' >> LICENSE && \
    cat licenses/OpenCV-LICENSE.txt >> LICENSE

# Models are supplied by scripts/build.py after checksum verification.
# No enrollment data is accepted by the build-context allowlist.
RUN . /opt/axis/acapsdk/environment-setup* && \
    dlpu_assets=() && \
    if [[ -f model/yunet_int8.tflite && -f model/yunet_runtime.json ]]; then \
      dlpu_assets=(-a model/yunet_int8.tflite -a model/yunet_runtime.json); \
    elif [[ -e model/yunet_int8.tflite || -e model/yunet_runtime.json ]]; then \
      echo "Incomplete DLPU candidate: model and contract must be supplied together" >&2; exit 1; \
    fi && \
    acap-build . \
      "${dlpu_assets[@]}" \
      -a model/face_detection_yunet_2023mar.onnx \
      -a model/face_recognition_sface_2021dec.onnx \
      -a licenses/YuNet-LICENSE.txt \
      -a licenses/SFace-LICENSE.txt \
      -a licenses/OpenCV-LICENSE.txt \
      -a licenses/nlohmann-JSON-LICENSE.txt \
      -a certs/ca-certificates.crt && \
    mkdir -p /opt/output && \
    cp ./*.eap ./*_LICENSE.txt /opt/output/

CMD ["/bin/true"]
