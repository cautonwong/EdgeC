#!/usr/bin/env python3
"""generate_sbom.py - emit standard SBOMs (SPDX JSON + CycloneDX JSON).

Merges the third-party ledgers ci/dependencies.json (pinned external
dependencies) and ci/third-party.json (vendored components), plus
ci/local-components.json (prebuilt .local / system libraries) so the
published SBOM does not silently drop components the legacy
edgec-sbom-v1 output used to list. The legacy format is deprecated;
these two standard formats are the external contract.

Usage:
    python3 ci/generate_sbom.py --root . --out build/sbom

Writes <out>/sbom.spdx.json and <out>/sbom.cyclonedx.json.
Set SOURCE_DATE_EPOCH for a reproducible creation timestamp.
"""

import argparse
import datetime
import hashlib
import json
import os
import re
import sys
import uuid

# Ledger license strings -> SPDX license expressions. Only entries whose
# ledger spelling is not already a usable SPDX expression are listed;
# the mapping never narrows a grant (LGPL-2.1 stays the deprecated SPDX
# identifier rather than guessing -only vs -or-later).
LICENSE_EXPRESSIONS = {
    # third-party/open62541 ships LICENSE (MPL-2.0) and LICENSE-CC0
    # (CC0-1.0); the ledger note records both.
    "open62541": "MPL-2.0 AND CC0-1.0",
    "sqlite3": "LicenseRef-Public-Domain",
}
# Root package license: the repository LICENSE file (Apache License 2.0).
# SPDX and CycloneDX root entries must agree on this, never NOASSERTION.
ROOT_LICENSE = "Apache-2.0"
EXTRACTED_LICENSES = [
    {
        "licenseId": "LicenseRef-Public-Domain",
        "name": "Public Domain",
        "extractedText": "Declared as Public Domain in ci/local-components.json.",
    }
]


def load_entries(root, rel, key, source, problems):
    path = os.path.join(root, rel)
    try:
        with open(path, encoding="utf-8") as handle:
            entries = json.load(handle).get(key, [])
    except (OSError, ValueError) as exc:
        problems.append(f"cannot read {rel}: {exc}")
        return []
    for entry in entries:
        entry["_source"] = entry.get("source", source)
        entry["_ledger"] = rel
    return entries


def collect(root):
    problems = []
    entries = []
    entries += load_entries(root, "ci/dependencies.json", "dependencies",
                            "external", problems)
    entries += load_entries(root, "ci/third-party.json", "components",
                            "vendored", problems)
    entries += load_entries(root, "ci/local-components.json", "components",
                            "local-prefix", problems)
    seen = set()
    for entry in entries:
        name = entry.get("name", "")
        for field in ("name", "version", "license", "repository"):
            if not entry.get(field):
                problems.append(f"{entry.get('_ledger')}: '{name}' missing {field}")
        if name in seen:
            problems.append(f"duplicate component name: {name}")
        seen.add(name)
    if not entries:
        problems.append("no components declared in any ledger")
    return entries, problems


def license_expression(entry):
    return LICENSE_EXPRESSIONS.get(entry["name"], entry["license"])


def spdx_id(name):
    return "SPDXRef-Package-" + re.sub(r"[^A-Za-z0-9.-]", "-", name)


def creation_time():
    epoch = os.environ.get("SOURCE_DATE_EPOCH")
    if epoch:
        moment = datetime.datetime.fromtimestamp(int(epoch), datetime.timezone.utc)
    else:
        moment = datetime.datetime.now(datetime.timezone.utc)
    return moment.strftime("%Y-%m-%dT%H:%M:%SZ")


def content_digest(entries):
    canonical = json.dumps(
        [{k: v for k, v in sorted(e.items()) if not k.startswith("_")}
         for e in entries],
        sort_keys=True).encode("utf-8")
    return hashlib.sha256(canonical).hexdigest()


def build_spdx(entries):
    packages = []
    relationships = [{
        "spdxElementId": "SPDXRef-DOCUMENT",
        "relationshipType": "DESCRIBES",
        "relatedSpdxElement": "SPDXRef-Package-EdgeC",
    }]
    for entry in entries:
        package = {
            "SPDXID": spdx_id(entry["name"]),
            "name": entry["name"],
            "versionInfo": entry["version"],
            "downloadLocation": entry["repository"],
            "filesAnalyzed": False,
            "licenseConcluded": license_expression(entry),
            "licenseDeclared": license_expression(entry),
            "supplier": "NOASSERTION",
            "comment": f"source={entry['_source']}; ledger={entry['_ledger']}",
        }
        if entry.get("commit_sha"):
            package["comment"] += f"; commit={entry['commit_sha']}"
        if entry.get("note"):
            package["comment"] += f"; {entry['note']}"
        packages.append(package)
        relationships.append({
            "spdxElementId": "SPDXRef-Package-EdgeC",
            "relationshipType": "DEPENDS_ON",
            "relatedSpdxElement": spdx_id(entry["name"]),
        })
    document = {
        "spdxVersion": "SPDX-2.3",
        "dataLicense": "CC0-1.0",
        "SPDXID": "SPDXRef-DOCUMENT",
        "name": "EdgeC",
        "documentNamespace": f"urn:edgec:spdx:{content_digest(entries)[:32]}",
        "creationInfo": {
            "created": creation_time(),
            "creators": ["Tool: edgec-ci/generate_sbom.py"],
        },
        "packages": [{
            "SPDXID": "SPDXRef-Package-EdgeC",
            "name": "EdgeC",
            "downloadLocation": "NOASSERTION",
            "filesAnalyzed": False,
            "licenseConcluded": ROOT_LICENSE,
            "licenseDeclared": ROOT_LICENSE,
            "supplier": "NOASSERTION",
        }] + packages,
        "relationships": relationships,
    }
    if any(license_expression(e) == "LicenseRef-Public-Domain" for e in entries):
        document["hasExtractedLicensingInfos"] = EXTRACTED_LICENSES
    return document


def build_cyclonedx(entries):
    components = []
    for entry in entries:
        expression = license_expression(entry)
        if expression.startswith("LicenseRef-"):
            licenses = [{"license": {"name": entry["license"]}}]
        elif " AND " in expression or " OR " in expression:
            licenses = [{"expression": expression}]
        else:
            licenses = [{"license": {"id": expression}}]
        properties = [
            {"name": "edgec:source", "value": entry["_source"]},
            {"name": "edgec:ledger", "value": entry["_ledger"]},
        ]
        if entry.get("commit_sha"):
            properties.append({"name": "edgec:commit_sha",
                               "value": entry["commit_sha"]})
        for artifact in entry.get("artifacts", []):
            properties.append({"name": "edgec:artifact", "value": artifact})
        component = {
            "type": "library",
            "bom-ref": f"pkg:generic/{entry['name']}@{entry['version']}",
            "name": entry["name"],
            "version": entry["version"],
            "licenses": licenses,
            "externalReferences": [{
                "type": "vcs",
                "url": entry["repository"],
            }],
            "properties": properties,
        }
        if entry.get("note"):
            component["description"] = entry["note"]
        components.append(component)
    serial = uuid.uuid5(uuid.NAMESPACE_URL,
                        "urn:edgec:cyclonedx:" + content_digest(entries))
    return {
        "bomFormat": "CycloneDX",
        "specVersion": "1.5",
        "serialNumber": f"urn:uuid:{serial}",
        "version": 1,
        "metadata": {
            "timestamp": creation_time(),
            # CycloneDX 1.5 tools choice: {components: [...]} (the legacy
            # [{vendor, name}] array form is pre-1.5).
            "tools": {
                "components": [{
                    "type": "application",
                    "group": "EdgeC",
                    "name": "ci/generate_sbom.py",
                }],
            },
            "component": {
                "type": "application",
                "bom-ref": "pkg:generic/EdgeC",
                "name": "EdgeC",
                "licenses": [{"license": {"id": ROOT_LICENSE}}],
            },
        },
        "components": components,
        "dependencies": [{
            "ref": "pkg:generic/EdgeC",
            "dependsOn": [c["bom-ref"] for c in components],
        }],
    }


def main():
    parser = argparse.ArgumentParser(description="Generate SPDX + CycloneDX SBOMs")
    parser.add_argument("--root", default=".", help="Repository root")
    parser.add_argument("--out", required=True, help="Output directory")
    args = parser.parse_args()

    entries, problems = collect(args.root)
    if problems:
        print(f"❌ [SBOM_GENERATE] {len(problems)} problem(s):")
        for problem in problems:
            print(f"  - {problem}")
        return 1

    os.makedirs(args.out, exist_ok=True)
    outputs = {
        "sbom.spdx.json": build_spdx(entries),
        "sbom.cyclonedx.json": build_cyclonedx(entries),
    }
    for filename, document in outputs.items():
        path = os.path.join(args.out, filename)
        with open(path, "w", encoding="utf-8") as handle:
            json.dump(document, handle, indent=2)
            handle.write("\n")
        print(f"   {path}")
    print(f"✅ [SBOM_GENERATE] SPDX + CycloneDX SBOMs for "
          f"{len(entries)} component(s).")
    return 0


if __name__ == "__main__":
    sys.exit(main())
