"""Synthetic parser tests only. No host, signing or release evidence."""
import hashlib
import json
import plistlib
import shutil
import subprocess
import tempfile
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch
from urllib.parse import quote, unquote

import validate_v004 as gate


class InstallerChecks(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.args = SimpleNamespace(source="1" * 40, sdk="9.9.9", sdk_archive=self.root / "Pulp SDK.tar.gz",
                                    vellum_version="0.2.13", vellum_archive=self.root / "Vellum SDK.tar.gz",
                                    pulp="2" * 40, team="A" * 10,
                                    package=self.root / "test.pkg")
        self.args.sdk_archive.write_bytes(b"synthetic Pulp SDK")
        self.args.vellum_archive.write_bytes(b"synthetic Vellum SDK")
        self.args.sdk_archive_sha256 = hashlib.sha256(self.args.sdk_archive.read_bytes()).hexdigest()
        self.args.vellum_archive_sha256 = hashlib.sha256(self.args.vellum_archive.read_bytes()).hexdigest()
        self.args.package.touch()
        self.bundles = {}
        self.distribution = self.root / "expanded/Distribution"
        document = ET.Element("installer-gui-script")
        ET.SubElement(document, "title").text = "TONE3000 0.0.4"
        outline = ET.SubElement(document, "choices-outline")
        for path, fmt in gate.BUNDLES.items():
            suffix, choice_id = {
                "Standalone": ("app", "tone3000-native-preview"),
                "AU": ("au", "plugin-0-au"),
                "VST3": ("vst3", "plugin-0-vst3"),
                "CLAP": ("clap", "plugin-0-clap"),
                "AAX": ("aax", "plugin-0-aax"),
            }[fmt]
            component_name = f"{gate.NAME}.{suffix}.pkg"
            receipt = f"com.pulp.TONE3000.{choice_id}.pkg"
            ET.SubElement(outline, "line", choice=choice_id)
            choice = ET.SubElement(document, "choice", id=choice_id)
            ET.SubElement(choice, "pkg-ref", id=receipt)
            ref = ET.SubElement(document, "pkg-ref", id=receipt, version="0.0.4")
            ref.text = "#" + quote(component_name)
            metadata = ET.SubElement(document, "pkg-ref", id=receipt)
            bundle_id = gate.BUNDLE_ID if fmt == "Standalone" else f"{gate.BUNDLE_ID}.{fmt.lower()}"
            ET.SubElement(ET.SubElement(metadata, "bundle-version"), "bundle", path=str(path),
                          id=bundle_id, CFBundleVersion="0.0.4", CFBundleShortVersionString="0.0.4")
            component = self.root / "expanded" / component_name
            bundle = component / "Payload" / path
            self.bundles[fmt] = bundle
            contents = bundle / "Contents"
            (contents / "MacOS").mkdir(parents=True)
            (contents / "Resources").mkdir()
            (component / "PackageInfo").write_text(
                f'<pkg-info identifier="{receipt}" version="0.0.4" install-location="/"/>')
            (component / "Bom").touch()
            binary = contents / "MacOS" / gate.NAME
            binary.write_bytes(b"\0binary")
            binary.chmod(0o755)
            (contents / "Info.plist").write_bytes(plistlib.dumps(dict(
                CFBundleIdentifier=bundle_id, CFBundleVersion="0.0.4",
                CFBundleShortVersionString="0.0.4", CFBundleExecutable=gate.NAME)))
            self.record(fmt).write_text(json.dumps({
                "schema": "pulp.build-info.v1", "build": {"type": "Release"},
                "product": dict(name=gate.NAME, bundle_id=gate.BUNDLE_ID, format=fmt,
                                version="0.0.4", source_git_sha=self.args.source, source_git_dirty=False),
                "pulp_sdk": dict(version=self.args.sdk, provenance_kind="release", source_git_sha=self.args.pulp,
                                 archive_sha256=self.args.sdk_archive_sha256,
                                 vellum_version=self.args.vellum_version,
                                 vellum_archive_sha256=self.args.vellum_archive_sha256),
                "runtime_pins": {"pulp": dict(sdk_version=self.args.sdk, source_git_sha=self.args.pulp,
                                               source_git_dirty=False, build_type="Release")},
            }))
        ET.ElementTree(document).write(self.distribution)

    def record(self, fmt):
        return self.bundles[fmt] / "Contents/Resources/pulp-build-info.json"

    def check(self, fail=None):
        def fake_run(*cmd):
            if cmd[0] == fail:
                raise subprocess.CalledProcessError(1, cmd)
            if cmd[0] == "lsbom":
                payload = cmd[-1].parent / "Payload"
                return cmd[-1].read_text() or "\n".join(str(p.relative_to(payload)) for p in payload.rglob("*"))
            if cmd[:2] == ("pkgutil", "--check-signature"):
                return "    1. Developer ID Installer: Example (AAAAAAAAAA)\n"
            if cmd[:2] == ("pkgutil", "--expand-full"):
                shutil.copytree(self.root / "expanded", cmd[-1], symlinks=True)
            return ""
        with patch.object(gate, "run", side_effect=fake_run) as calls, patch("builtins.print"):
            gate.validate(self.args)
        return [call.args for call in calls.call_args_list]

    def test_all_bundles_and_package_checked(self):
        calls = self.check()
        self.assertEqual(5, sum(c[0] == "codesign" and "--strict" in c and "--deep" in c for c in calls))
        self.assertEqual(5, sum(c[0] == "lsbom" for c in calls))
        self.assertIn(("xcrun", "stapler", "validate", self.args.package.resolve()), calls)
        self.assertIn(("spctl", "--assess", "--type", "install", self.args.package.resolve()), calls)
        self.assertFalse(any(c[0] == gate.WRAPTOOL for c in calls),
                         "unwrapped AAX must not require optional Fusion")

    def test_pace_envelope_is_verified_when_present(self):
        bundle = self.bundles["AAX"]
        inner = bundle / "Contents/__Pace_Eden.bundle"
        signature = inner / "Contents/Resources/Signatures/codesign.dsig"
        signature.parent.mkdir(parents=True)
        signature.write_bytes(b"synthetic PACE signature")
        link = bundle / "Contents/Resources/__Pace_Eden/Signatures/codesign.dsig"
        link.parent.mkdir(parents=True)
        link.symlink_to("../../../__Pace_Eden.bundle/Contents/Resources/Signatures/codesign.dsig")
        with patch.object(gate, "run", return_value="") as calls, patch("builtins.print"):
            gate.check_bundle(bundle, "AAX", self.args, self.args.sdk_archive_sha256,
                              self.args.vellum_archive_sha256)
        observed = [call.args for call in calls.call_args_list]
        self.assertTrue(any(c[0] == gate.WRAPTOOL and c[-1] == bundle for c in observed))
        self.assertTrue(any(c[0] == "codesign" and c[-1] == inner for c in observed))

    def test_wrapped_aax_passes_full_payload_validation(self):
        bundle = self.bundles["AAX"]
        inner = bundle / gate.PACE_BUNDLE
        signature = inner / "Contents/Resources/Signatures/codesign.dsig"
        signature.parent.mkdir(parents=True)
        signature.write_bytes(b"synthetic PACE signature")
        link = bundle / gate.PACE_LINK
        link.parent.mkdir(parents=True)
        link.symlink_to(gate.PACE_LINK_TARGET)
        (inner / "Contents/Info.plist").write_bytes(plistlib.dumps({
            "CFBundleIdentifier": gate.PACE_ID,
            "CFBundleVersion": "6.0.1.6847",
            "CFBundleShortVersionString": "6.0.1 GM (b6847, f802503d)",
            "CFBundleExecutable": "__Pace_Eden",
            "CFBundlePackageType": "BNDL",
        }))
        document = ET.parse(self.distribution)
        parent = next(ref for ref in document.findall("pkg-ref[bundle-version]")
                      if ref[0][0].get("path", "").endswith(".aaxplugin"))
        aax_path = next(path for path, fmt in gate.BUNDLES.items() if fmt == "AAX")
        ET.SubElement(parent[0], "bundle", path=str(aax_path / gate.PACE_BUNDLE),
                      id=gate.PACE_ID, CFBundleVersion="6.0.1.6847",
                      CFBundleShortVersionString="6.0.1 GM (b6847, f802503d)")
        document.write(self.distribution)
        calls = self.check()
        self.assertTrue(any(c[0] == gate.WRAPTOOL and c[-1].suffix == ".aaxplugin"
                            for c in calls))

    def _prepare_pace_payload(self, identifier=gate.PACE_ID):
        bundle = self.bundles["AAX"]
        inner = bundle / gate.PACE_BUNDLE
        signature = inner / "Contents/Resources/Signatures/codesign.dsig"
        signature.parent.mkdir(parents=True)
        signature.write_bytes(b"synthetic PACE signature")
        (inner / "Contents/Info.plist").write_bytes(plistlib.dumps({
            "CFBundleIdentifier": identifier,
            "CFBundleVersion": "6.0.1.6847",
            "CFBundleShortVersionString": "6.0.1 GM (b6847, f802503d)",
            "CFBundleExecutable": "__Pace_Eden",
            "CFBundlePackageType": "BNDL",
        }))
        link = bundle / gate.PACE_LINK
        link.parent.mkdir(parents=True)
        link.symlink_to(gate.PACE_LINK_TARGET)
        return bundle

    def test_pace_metadata_is_required_when_nested_bundle_exists(self):
        self._prepare_pace_payload()
        with self.assertRaisesRegex(ValueError, "outer Distribution metadata reference mismatch"):
            self.check()

    def test_pace_metadata_id_must_be_the_pace_bundle_id(self):
        self._prepare_pace_payload(identifier="com.example.unrelated")
        document = ET.parse(self.distribution)
        parent = next(ref for ref in document.findall("pkg-ref[bundle-version]")
                      if ref[0][0].get("path", "").endswith(".aaxplugin"))
        aax_path = next(path for path, fmt in gate.BUNDLES.items() if fmt == "AAX")
        ET.SubElement(parent[0], "bundle", path=str(aax_path / gate.PACE_BUNDLE),
                      id="com.example.unrelated", CFBundleVersion="6.0.1.6847",
                      CFBundleShortVersionString="6.0.1 GM (b6847, f802503d)")
        document.write(self.distribution)
        with self.assertRaisesRegex(ValueError, "nested PACE metadata mismatch"):
            self.check()

    def test_partial_pace_envelope_fails_closed(self):
        bundle = self.bundles["AAX"]
        (bundle / "Contents/Resources/__Pace_Eden").mkdir(parents=True)
        with patch.object(gate, "run", return_value=""), self.assertRaisesRegex(
                ValueError, "incomplete PACE/Fusion envelope"):
            gate.check_bundle(bundle, "AAX", self.args, self.args.sdk_archive_sha256,
                              self.args.vellum_archive_sha256)

    @unittest.skipUnless(all(shutil.which(tool) for tool in ("pkgbuild", "productbuild", "pkgutil")),
                         "requires macOS installer tools")
    def test_native_productbuild_manifest_with_synthetic_payloads(self):
        # Exercise Apple's actual metadata and URL encoding, including the optional
        # nested PACE bundle that productbuild adds to the AAX metadata.
        aax = self.bundles["AAX"]
        inner = aax / gate.PACE_BUNDLE
        signature = inner / "Contents/Resources/Signatures/codesign.dsig"
        signature.parent.mkdir(parents=True)
        signature.write_bytes(b"synthetic PACE signature")
        (inner / "Contents/Info.plist").write_bytes(plistlib.dumps({
            "CFBundleIdentifier": gate.PACE_ID,
            "CFBundleVersion": "6.0.1.6847",
            "CFBundleShortVersionString": "6.0.1 GM (b6847, f802503d)",
            "CFBundleExecutable": "__Pace_Eden",
            "CFBundlePackageType": "BNDL",
        }))
        link = aax / gate.PACE_LINK
        link.parent.mkdir(parents=True)
        link.symlink_to(gate.PACE_LINK_TARGET)
        document = ET.parse(self.distribution)
        root = document.getroot()
        root.set("minSpecVersion", "2")
        for ref in root.findall("pkg-ref"):
            if "version" not in ref.attrib:
                root.remove(ref)  # productbuild must generate these from the bundle plists.
                continue
            ref.text = unquote(ref.text[1:])
            payload = self.root / "expanded" / ref.text / "Payload"
            subprocess.run(["pkgbuild", "--root", payload, "--identifier", ref.get("id"),
                            "--version", "0.0.4", "--install-location", "/", self.root / ref.text],
                           check=True, stdout=subprocess.DEVNULL)
        source = self.root / "distribution.xml"
        archive = self.root / "synthetic.pkg"
        expanded = self.root / "productbuild"
        document.write(source, encoding="utf-8", xml_declaration=True)
        subprocess.run(["productbuild", "--distribution", source, "--package-path", self.root, archive],
                       check=True, stdout=subprocess.DEVNULL)
        subprocess.run(["pkgutil", "--expand-full", archive, expanded], check=True)
        self.assertEqual(5, len(ET.parse(expanded / "Distribution").findall("pkg-ref[bundle-version]")))
        self.assertEqual(5, len(gate.check_distribution(expanded)))
        aax_ref = next(ref for ref in ET.parse(expanded / "Distribution").findall("pkg-ref[bundle-version]")
                       if ref[0][0].get("path", "").endswith(".aaxplugin"))
        self.assertEqual(2, len(aax_ref[0]), "productbuild must retain nested PACE metadata")

    def test_missing_au(self):
        shutil.rmtree(self.bundles["AU"])
        with self.assertRaisesRegex(ValueError, "missing formats.*AU"):
            self.check()

    def test_duplicate_bundle(self):
        expanded = self.root / "expanded"
        other = expanded / f"{gate.NAME}.clap.pkg" / "Payload"
        shutil.copytree(self.bundles["AU"], other / "Library/Audio/Plug-Ins/Components" / self.bundles["AU"].name)
        with self.assertRaisesRegex(ValueError, "duplicate|wrong component"):
            self.check()

    def test_appledouble_only_in_second_component_bom(self):
        (self.root / "expanded/TONE3000 Native Preview.vst3.pkg/Bom").write_text("./Library/._metadata\n")
        with self.assertRaisesRegex(ValueError, "AppleDouble"):
            self.check()

    def test_extra_top_level_component_is_rejected(self):
        extra = self.root / "expanded/extra.pkg"
        (extra / "Payload").mkdir(parents=True)
        (extra / "PackageInfo").write_text('<pkg-info version="0.0.4" install-location="/"/>')
        (extra / "Bom").write_text(".\n")
        with self.assertRaisesRegex(ValueError, "unexpected top-level component set"):
            self.check()

    def test_distribution_version_is_checked(self):
        path = self.root / "expanded/Distribution"
        path.write_text(path.read_text().replace("TONE3000 0.0.4", "TONE3000 0.0.3"))
        with self.assertRaisesRegex(ValueError, "outer Distribution title"):
            self.check()

    def test_each_component_must_be_reachable_from_its_own_choice(self):
        original = self.distribution.read_bytes()
        for change in ("missing line", "duplicate line", "missing choice", "wrong ref", "deselected"):
            with self.subTest(change=change):
                document = ET.fromstring(original)
                outline = document.find("choices-outline")
                choice = document.find("choice[@id='plugin-0-au']")
                if change == "missing line":
                    outline.remove(outline.find("line[@choice='plugin-0-au']"))
                elif change == "duplicate line":
                    ET.SubElement(outline, "line", choice="plugin-0-au")
                elif change == "missing choice":
                    document.remove(choice)
                elif change == "wrong ref":
                    choice.find("pkg-ref").set("id", "com.pulp.TONE3000.plugin-0-clap.pkg")
                else:
                    choice.set("selected", "false")
                ET.ElementTree(document).write(self.distribution)
                with self.assertRaisesRegex(ValueError, "Distribution"):
                    self.check()

    def test_only_exact_top_level_targets_are_allowed(self):
        original = self.distribution.read_bytes()
        for change in ("other/", "..%2F", "duplicate target", "extra unversioned", "choice target",
                       "missing declaration", "missing version", "inactive"):
            with self.subTest(change=change):
                document = ET.fromstring(original)
                ref = document.find("pkg-ref[@version]")
                if change == "duplicate target":
                    document.append(ref)
                elif change == "extra unversioned":
                    ET.SubElement(document, "pkg-ref", id=ref.get("id")).text = "#other/extra.pkg"
                elif change == "missing declaration":
                    document.remove(ref)
                elif change == "missing version":
                    del ref.attrib["version"]
                elif change == "inactive":
                    ref.set("active", "false")
                elif change == "choice target":
                    document.find("choice/pkg-ref").text = "#other/extra.pkg"
                else:
                    ref.text = "#" + change + ref.text[1:]
                ET.ElementTree(document).write(self.distribution)
                with self.assertRaisesRegex(ValueError, "Distribution"):
                    self.check()

    def test_package_receipt_must_match_choice(self):
        path = self.root / "expanded/TONE3000 Native Preview.au.pkg/PackageInfo"
        path.write_text(path.read_text().replace("plugin-0-au", "plugin-0-vst3"))
        with self.assertRaisesRegex(ValueError, "component identity"):
            self.check()

    def test_productbuild_metadata_cannot_supply_or_redirect_a_target(self):
        original = self.distribution.read_bytes()
        for change in ("duplicate", "mismatched bundle", "hidden target"):
            with self.subTest(change=change):
                document = ET.fromstring(original)
                metadata = document.find("pkg-ref[bundle-version]")
                if change == "duplicate":
                    document.append(metadata)
                elif change == "mismatched bundle":
                    metadata.find("bundle-version/bundle").set("path", "Applications/Other.app")
                else:
                    metadata.find("bundle-version").tail = "#other/extra.pkg"
                ET.ElementTree(document).write(self.distribution)
                with self.assertRaisesRegex(ValueError, "Distribution metadata"):
                    self.check()

    def test_every_productbuild_metadata_record_is_required(self):
        original = self.distribution.read_bytes()
        for count in (1, 5):
            with self.subTest(removed=count):
                document = ET.fromstring(original)
                for ref in document.findall("pkg-ref[bundle-version]")[:count]:
                    document.remove(ref)
                ET.ElementTree(document).write(self.distribution)
                with self.assertRaisesRegex(ValueError, "Distribution metadata"):
                    self.check()

    def test_productbuild_metadata_must_match_the_bundle_and_version_exactly(self):
        original = self.distribution.read_bytes()
        for change in ("version attribute", "bundle attribute", "version text", "bundle text",
                       "nested element", "id", "CFBundleVersion", "CFBundleShortVersionString"):
            with self.subTest(change=change):
                document = ET.fromstring(original)
                version = document.find("pkg-ref/bundle-version")
                bundle = version.find("bundle")
                if change == "version attribute":
                    version.set("unexpected", "true")
                elif change == "bundle attribute":
                    bundle.set("unexpected", "true")
                elif change == "version text":
                    version.text = "#other.pkg"
                elif change == "bundle text":
                    bundle.text = "#other.pkg"
                elif change == "nested element":
                    ET.SubElement(bundle, "other")
                else:
                    bundle.set(change, "stale")
                ET.ElementTree(document).write(self.distribution)
                with self.assertRaisesRegex(ValueError, "Distribution metadata"):
                    self.check()

    def test_inconsistent_bom(self):
        (self.root / "expanded/TONE3000 Native Preview.vst3.pkg/Bom").write_text("./Library/other\n")
        with self.assertRaisesRegex(ValueError, "manifest and extracted payload differ"):
            self.check()

    def test_ambiguous_record(self):
        path = self.record("AAX")
        path.write_text(path.read_text().replace('"source_git_dirty": false',
                                               '"source_git_dirty": true, "source_git_dirty": false'))
        with self.assertRaisesRegex(ValueError, "duplicate build-info"):
            self.check()

    def test_binary_marker(self):
        provider = self.bundles["CLAP"] / "Contents/MacOS/provider.dylib"
        for marker in ("PULP_PARTIAL_RENDERING_DEBUG", "PULP_TRACING_COMPILED_IN__DO_NOT_SHIP",
                       "PULP_RELOAD_DEV_WATCHER_ACTIVE"):
            with self.subTest(marker=marker):
                provider.write_bytes(b"\x00\xff" + marker.encode() + b"\x00")
                with self.assertRaisesRegex(ValueError, "forbidden marker " + marker):
                    self.check()

    def test_wrong_provenance_in_one_bundle(self):
        path = self.record("AAX")
        original = path.read_text()
        for field, value in (("source_git_sha", "3" * 40), ("source_git_dirty", True),
                             ("source_git_dirty", 0), ("version", "0.0.3"), ("format", "AU")):
            with self.subTest(field=field, value=value), self.assertRaisesRegex(ValueError, "product provenance"):
                info = json.loads(original)
                info["product"][field] = value
                info["unrelated"] = self.args.source
                path.write_text(json.dumps(info))
                self.check()

    def test_dirty_runtime(self):
        path = self.record("AU")
        info = json.loads(path.read_text())
        info["runtime_pins"]["pulp"]["source_git_dirty"] = True
        path.write_text(json.dumps(info))
        with self.assertRaisesRegex(ValueError, "SDK/Vellum provenance"):
            self.check()

    def test_unapproved_sdk_or_vellum_archive_is_rejected(self):
        path = self.record("AU")
        original = path.read_text()
        for field, value in (("archive_sha256", "5" * 64),
                             ("vellum_version", "0.2.12"),
                             ("vellum_archive_sha256", "6" * 64)):
            with self.subTest(field=field), self.assertRaisesRegex(ValueError, "SDK/Vellum provenance"):
                info = json.loads(original)
                info["pulp_sdk"][field] = value
                path.write_text(json.dumps(info))
                self.check()
        path.write_text(original)

    def test_altered_archive_fails_even_when_all_five_records_match_approved_hash(self):
        for archive, name in ((self.args.sdk_archive, "Pulp"), (self.args.vellum_archive, "Vellum")):
            original = archive.read_bytes()
            archive.write_bytes(original + b"tampered")
            with self.subTest(archive=name), self.assertRaisesRegex(ValueError, name + ".*SHA-256"):
                self.check()
            archive.write_bytes(original)

    def test_empty_or_missing_archive_is_rejected(self):
        self.args.sdk_archive.write_bytes(b"")
        self.args.sdk_archive_sha256 = hashlib.sha256(b"").hexdigest()
        with self.assertRaisesRegex(ValueError, "Pulp.*archive.*nonempty"):
            self.check()
        self.args.sdk_archive.unlink()
        with self.assertRaisesRegex(ValueError, "Pulp.*archive.*nonempty"):
            self.check()

    def test_changed_archive_and_updated_pin_cannot_reuse_old_build_info(self):
        self.args.vellum_archive.write_bytes(b"replacement SDK")
        self.args.vellum_archive_sha256 = hashlib.sha256(self.args.vellum_archive.read_bytes()).hexdigest()
        with self.assertRaisesRegex(ValueError, "SDK/Vellum provenance"):
            self.check()

    def test_missing_archive_identity_is_rejected(self):
        path = self.record("AU")
        info = json.loads(path.read_text())
        del info["pulp_sdk"]["vellum_archive_sha256"]
        path.write_text(json.dumps(info))
        with self.assertRaisesRegex((ValueError, KeyError), "SDK/Vellum provenance|vellum_archive_sha256"):
            self.check()

    def test_held_versions_fail_even_if_every_record_agrees(self):
        for sdk, vellum, reason in (
                ("1.311.0", "0.2.13", "held Pulp SDK"),
                ("1.312.0", "0.2.12", "held Pulp SDK"),
                ("01.0311.0", "0.2.13", "held Pulp SDK"),
                ("9.9.9", "0.2.12", "held Vellum"),
                ("9.9.9", "0.02.012", "held Vellum")):
            with self.subTest(sdk=sdk, vellum=vellum):
                self.args.sdk = sdk
                self.args.vellum_version = vellum
                for fmt in self.bundles:
                    path = self.record(fmt)
                    info = json.loads(path.read_text())
                    info["pulp_sdk"].update(version=sdk, vellum_version=vellum)
                    info["runtime_pins"]["pulp"]["sdk_version"] = sdk
                    path.write_text(json.dumps(info))
                with self.assertRaisesRegex(ValueError, reason):
                    self.check()

    def test_failed_verification_stops_release(self):
        for tool in ("pkgutil", "lsbom", "codesign", "xcrun", "spctl"):
            with self.subTest(tool=tool), self.assertRaises(subprocess.CalledProcessError):
                self.check(fail=tool)

    def test_pace_verification_failure_stops_release(self):
        bundle = self.bundles["AAX"]
        inner = bundle / "Contents/__Pace_Eden.bundle"
        signature = inner / "Contents/Resources/Signatures/codesign.dsig"
        signature.parent.mkdir(parents=True)
        signature.write_bytes(b"synthetic PACE signature")
        link = bundle / "Contents/Resources/__Pace_Eden/Signatures/codesign.dsig"
        link.parent.mkdir(parents=True)
        link.symlink_to("../../../__Pace_Eden.bundle/Contents/Resources/Signatures/codesign.dsig")

        def fail_wraptool(*cmd):
            if cmd[0] == gate.WRAPTOOL:
                raise subprocess.CalledProcessError(1, cmd)
            return ""

        with patch.object(gate, "run", side_effect=fail_wraptool), self.assertRaises(
                subprocess.CalledProcessError):
            gate.check_bundle(bundle, "AAX", self.args, self.args.sdk_archive_sha256,
                              self.args.vellum_archive_sha256)


if __name__ == "__main__":
    unittest.main()
