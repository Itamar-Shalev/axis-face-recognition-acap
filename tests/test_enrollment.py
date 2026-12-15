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
    @staticmethod
    def profile_gallery():
        data = sample_gallery()
        group_id = "g" + "1" * 32
        photo_id = "r" + "2" * 32
        person = data["people"][0]
        person.update({"id": "p" + "3" * 32, "group_ids": [group_id],
                       "reference_images": [photo_id],
                       "references": [{"id": photo_id, "image_id": photo_id}],
                       "primary_reference_id": photo_id, "created_at": "2026-12-10T00:00:00Z"})
        data["groups"] = [{"id": group_id, "name": "Employees"}]
        return data

    def test_v4_metadata_and_limits(self):
        data = self.profile_gallery()
        data["groups"][0]["color"] = "#4a9b20"
        person = data["people"][0]
        person.update(enabled=False, notes="מבחן", valid_from="2024-02-29", valid_until="2026-12-30")
        self.assertEqual(enroll.validate_gallery(data), data)
        for key, invalid in (("enabled", 0), ("notes", "A" * 1025), ("valid_from", "2025-02-29"),
                             ("valid_until", "2024-02-28"), ("valid_until", None)):
            with self.subTest(key=key), self.assertRaises(ValueError):
                enroll.validate_gallery({**data, "people": [{**person, key: invalid}]})
        large = sample_gallery()
        large["people"] = [{"name": str(i), "templates": [[1., 0., 0.]] * 2} for i in range(1000)]
        enroll.validate_gallery(large)
        large["people"][0]["templates"].append([1., 0., 0.])
        with self.assertRaises(ValueError):
            enroll.validate_gallery(large)

    def test_cli_append_preserves_gui_profiles_and_groups(self):
        data = self.profile_gallery()
        before = copy.deepcopy(data)
        person = data["people"][0]
        enroll.update_person_templates(person, [[0.0, 1.0, 0.0]], replace=False)
        self.assertEqual(person["templates"], [[1.0, 0.0, 0.0], [0.0, 1.0, 0.0]])
        self.assertEqual(person["references"][0], before["people"][0]["references"][0])
        self.assertTrue(enroll.valid_identifier(person["references"][1]["id"], "r"))
        self.assertEqual(person["references"][1]["image_id"], "")
        for field in ("id", "name", "primary_reference_id", "group_ids", "reference_images", "created_at"):
            self.assertEqual(person[field], before["people"][0][field])
        self.assertEqual(data["groups"], before["groups"])
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "profile.json"
            enroll.save_gallery(path, data)
            self.assertEqual(enroll.load_gallery(path), data)

    def test_cli_replace_clears_replaced_photos_but_keeps_profile_memberships(self):
        data = self.profile_gallery()
        person = data["people"][0]
        before = copy.deepcopy(person)
        enroll.update_person_templates(person, [[0.0, 0.0, 1.0]], replace=True)
        self.assertEqual(person["templates"], [[0.0, 0.0, 1.0]])
        self.assertEqual(person["reference_images"], [])
        self.assertEqual(person["primary_reference_id"], "")
        self.assertEqual(len(person["references"]), 1)
        self.assertEqual(person["references"][0]["image_id"], "")
        for field in ("id", "name", "group_ids", "created_at"):
            self.assertEqual(person[field], before[field])
        enroll.validate_gallery(data)

    def test_cli_append_migrates_old_gui_suffix_before_adding_imageless_template(self):
        data = self.profile_gallery()
        person = data["people"][0]
        person["templates"].insert(0, [0.0, 1.0, 0.0])
        del person["references"]
        del person["primary_reference_id"]
        photo = person["reference_images"][0]
        enroll.update_person_templates(person, [[0.0, 0.0, 1.0]], replace=False)
        self.assertEqual([ref["image_id"] for ref in person["references"]], ["", photo, ""])
        self.assertEqual(person["primary_reference_id"], photo)
        self.assertEqual(person["templates"], [[0.0, 1.0, 0.0], [1.0, 0.0, 0.0], [0.0, 0.0, 1.0]])
        enroll.validate_gallery(data)

    def test_cli_profile_metadata_rejects_invalid_alignment_or_membership(self):
        invalid_cases = []
        data = self.profile_gallery()
        data["people"][0]["references"] = []
        invalid_cases.append(data)
        data = self.profile_gallery()
        data["people"][0]["references"] = None
        invalid_cases.append(data)
        data = self.profile_gallery()
        data["people"][0]["primary_reference_id"] = "r" + "7" * 32
        invalid_cases.append(data)
        data = self.profile_gallery()
        data["people"][0]["group_ids"] = ["g" + "7" * 32]
        invalid_cases.append(data)
        data = self.profile_gallery()
        data["people"][0]["references"][0]["image_id"] = "../../other"
        invalid_cases.append(data)
        data = self.profile_gallery()
        data["groups"].append({"id": "g" + "7" * 32, "name": "employees"})
        invalid_cases.append(data)
        for data in invalid_cases:
            with self.subTest(data=data), self.assertRaises(ValueError):
                enroll.validate_gallery(data)

    def test_cli_reference_limit_does_not_partially_update_profile(self):
        data = self.profile_gallery()
        person = data["people"][0]
        before = copy.deepcopy(person)
        with self.assertRaises(ValueError):
            enroll.update_person_templates(person, [[0.0, 1.0, 0.0]] * 20, replace=False)
        self.assertEqual(person, before)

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
        data = self.profile_gallery()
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
            self.assertEqual(person.getNode("references").at(0).getNode("id").string(), "r" + "2" * 32)
            self.assertEqual(storage.getNode("groups").at(0).getNode("name").string(), "Employees")
        finally:
            storage.release()


if __name__ == "__main__":
    unittest.main()
