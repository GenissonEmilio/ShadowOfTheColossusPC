"""Package the v1.2.26 compilation recipe with the verified v1.2.25 kit."""
import hashlib
import json
from pathlib import Path
import sys

DESKTOP = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(DESKTOP))
from model import VERSION

RECIPE_VERSION = "1.2.26"
RECIPE_BASE_TAG = "v1.2.25"
RECIPE_BASE_COMMIT = "0883ed08f7e08169b185b1d857ee5d8b6b93d2ec"
RECIPE_BASE_SHA256 = {
    "linux-x86_64": "59d79c5d2b97c78a597e46182d70b125bd9ee1925edcd1f261b7802f47c523b0",
    "windows-x86_64": "73609493bbd9dea1785f03033b91b8e956a066f37ccfb09e2585c87787afed14",
}


def refresh_recipe(compiler, platform, version, archive_sha256):
    if (VERSION != RECIPE_VERSION or version != RECIPE_BASE_TAG
            or archive_sha256 != RECIPE_BASE_SHA256[platform]):
        raise ValueError("The recipe refresh requires the exact published v1.2.25 compiler kit")

    metadata = compiler / "manifest.json"
    manifest = json.loads(metadata.read_bytes())
    previous_id = manifest["build_id"]
    pipeline_digest = hashlib.sha256((DESKTOP / "pipeline.py").read_bytes()).digest()
    fingerprint = hashlib.sha256(
        b"sotc-compiler-recipe-v1\0" + bytes.fromhex(previous_id) + pipeline_digest
    )
    manifest["build_id"] = fingerprint.hexdigest()[:24]
    manifest["compatible_build_ids"] = [previous_id]
    metadata.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(f"Packaged compiler recipe {manifest['build_id']} with compatible cache {previous_id}", flush=True)
