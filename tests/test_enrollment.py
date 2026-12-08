"""Portable regression checks for enrollment data boundaries and atomic updates."""
import copy
import json
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import enroll
from fetch_model import MODEL_SHA256


def sample_gallery():
    # Synthetic unit vectors only: these are not biometric data.
    return {
        "schema_version": 1,
        "model_sha256": MODEL_SHA256["sface"],
        "embedding_dimension": 3,
        "people": [{"name": "Test Person", "templates": [[1.0, 0.0, 0.0]]}],
    }


class EnrollmentTests(unittest.TestCase):
    def test_valid_gallery_round_trip_and_unicode(self):
        data = sample_gallery()
        data["people"][0]["name"] = "איתמר"
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "private" / "gallery.json"
            enroll.save_gallery(path, data)
            self.assertEqual(enroll.load_gallery(path), data)

    def test_incompatible_model_and_schema_rejected(self):
        for field, value in (("schema_version", 2), ("schema_version", True),
                             ("model_sha256", "wrong-model"),
                             ("embedding_dimension", 0), ("embedding_dimension", True)):
            with self.subTest(field=field, value=value):
                data = sample_gallery()
                data[field] = value
                with self.assertRaises(ValueError):
                    enroll.validate_gallery(data)

    def test_bad_embeddings_rejected(self):
        for vector in ([float("nan"), 0, 0], [float("inf"), 0, 0],
                       [True, 0, 0], [0, 0, 0], [2, 0, 0], [1, 0], ["1", 0, 0]):
            with self.subTest(vector=vector):
                data = sample_gallery()
                data["people"][0]["templates"] = [vector]
                with self.assertRaises(ValueError):
                    enroll.validate_gallery(data)

    def test_names_cannot_spoof_logs(self):
        for name in ("", "Unknown", "unknown", " Test", "Test ",
                     "A\nB", "A\x00B", "A\u202eB", "A\u2028B"):
            with self.subTest(name=repr(name)):
                with self.assertRaises(ValueError):
                    enroll.validate_name(name)

    def test_duplicate_people_rejected(self):
        data = sample_gallery()
        data["people"].append(copy.deepcopy(data["people"][0]))
        with self.assertRaises(ValueError):
            enroll.validate_gallery(data)

    def test_failed_update_keeps_previous_file(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "gallery.json"
            enroll.save_gallery(path, sample_gallery())
            previous = path.read_bytes()
            invalid = sample_gallery()
            invalid["people"][0]["templates"] = [[0, 0, 0]]
            with self.assertRaises(ValueError):
                enroll.save_gallery(path, invalid)
            self.assertEqual(path.read_bytes(), previous)
            self.assertEqual(list(path.parent.glob(".gallery-*.tmp")), [])

    def test_duplicate_json_keys_rejected(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "gallery.json"
            path.write_text('{"schema_version":1,"schema_version":2}', encoding="utf-8")
            with self.assertRaises(ValueError):
                enroll.load_gallery(path)

    def test_reference_selection_deduplicates_images(self):
        with tempfile.TemporaryDirectory() as temporary:
            folder = Path(temporary)
            for name in ("a.jpg", "b.png", "notes.txt"):
                (folder / name).write_bytes(b"synthetic test fixture")
            result = enroll.image_paths([str(folder), str(folder / "a.jpg")])
            self.assertEqual([path.name for path in result], ["a.jpg", "b.png"])

    def test_empty_reference_selection_fails(self):
        with tempfile.TemporaryDirectory() as temporary:
            with self.assertRaises(ValueError):
                enroll.image_paths([temporary])

    def test_large_portrait_detection_is_bounded_and_preserves_aspect(self):
        # An odd width makes resize rounding relevant to the coordinate mapping.
        reference_size = enroll.bounded_image_size(1001, 1600, enroll.MAX_REFERENCE_EDGE)
        detection_size = enroll.bounded_image_size(*reference_size, enroll.MAX_DETECTION_EDGE)
        self.assertEqual(reference_size, (1001, 1600))
        self.assertEqual(detection_size, (400, 640))
        self.assertLessEqual(abs(detection_size[0] - 1001 * 640 / 1600), 0.5)

    def test_detection_does_not_upscale_small_images(self):
        for size in ((320, 180), (180, 320), (640, 360), (1, 1)):
            with self.subTest(size=size):
                self.assertEqual(enroll.bounded_image_size(*size, enroll.MAX_DETECTION_EDGE), size)

    def test_landscape_and_narrow_detection_sizes(self):
        self.assertEqual(enroll.bounded_image_size(1600, 900, enroll.MAX_DETECTION_EDGE),
                         (640, 360))
        self.assertEqual(enroll.bounded_image_size(1, 1600, enroll.MAX_DETECTION_EDGE),
                         (1, 640))

    def test_detection_mapping_preserves_box_landmarks_confidence_and_input(self):
        # Synthetic YuNet row: box, five landmark pairs, then confidence.
        face = [40.0, 80.0, 200.0, 320.0,
                80.0, 160.0, 160.0, 160.0, 120.0, 240.0,
                80.0, 320.0, 160.0, 320.0, 0.95]
        original = face.copy()
        mapped = enroll.map_detection_to_reference(face, (400, 640), (1001, 1600))
        expected = [100.1, 200.0, 500.5, 800.0,
                    200.2, 400.0, 400.4, 400.0, 300.3, 600.0,
                    200.2, 800.0, 400.4, 800.0, 0.95]
        for actual, wanted in zip(mapped, expected):
            self.assertAlmostEqual(actual, wanted)
        self.assertEqual(mapped[-1], face[-1])
        self.assertEqual(face, original)
        self.assertIsNot(mapped, face)

    def test_detection_mapping_without_resize_preserves_all_values(self):
        face = [10.0, 20.0, 50.0, 60.0,
                20.0, 30.0, 40.0, 30.0, 30.0, 40.0,
                20.0, 50.0, 40.0, 50.0, 0.91]
        self.assertEqual(enroll.map_detection_to_reference(face, (320, 240), (320, 240)),
                         face)

    def test_native_opencv_json_reader_accepts_enrollment(self):
        try:
            import cv2
        except ImportError:
            self.skipTest("Optional OpenCV interoperability check; install enrollment requirements")
        data = sample_gallery()
        data["people"][0]["name"] = "איתמר"
        serialized = json.dumps(data, ensure_ascii=False)
        storage = cv2.FileStorage(serialized, cv2.FILE_STORAGE_READ |
                                  cv2.FILE_STORAGE_MEMORY | cv2.FILE_STORAGE_FORMAT_JSON)
        try:
            self.assertTrue(storage.isOpened())
            self.assertEqual(storage.getNode("schema_version").real(), 1)
            person = storage.getNode("people").at(0)
            self.assertEqual(person.getNode("name").string(), "איתמר")
            self.assertEqual(person.getNode("templates").at(0).at(0).real(), 1.0)
        finally:
            storage.release()


if __name__ == "__main__":
    unittest.main()
