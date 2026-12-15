#!/usr/bin/env python3
"""The standards and obligations registers: one format, one guard, two domains (NET-STD, COMPLY.0).

Each register is a JSON file beside the module registry (cmake/<domain>-register.json, schema `cerid-register/1`).
An entry names what Cerid implements, plans or watches, its owning module, the ROADMAP rows that implement it, its
primary source with the date it was read, the date of its next review and the evidence that proves it. The
standards domain (cmake/standards-register.json, NET-STD) adds the specification with its revision and status in the
committed snapshot, the IANA or Cerid codepoints and the RFC 7696 agility checklist. The legal domain
(cmake/legal-register.json, COMPLY.0) adds the instrument and article with its jurisdiction, its official primary
source and the consolidated version read, the obligation in plain words, the products, data flows and channels
(scopes) it applies to, the check that proves it, its effective and sunset dates and a counsel-review flag.
docs/design/registers.md is the contract.

The guard fails, among the format errors, on:
  - a pinned draft (an implemented or planned entry) that has expired in the snapshot: an Internet-Draft expires 185
    days after it was posted unless the IESG or the RFC Editor holds it, and a posted date known only to the month or
    year counts from the first day of that period;
  - a pinned RFC that the snapshot records as obsoleted;
  - an entry or the register past its review date, a source read after today, or an RFC's or draft's source read
    after the snapshot (the only records the snapshot keeps);
  - a review schedule whose `next` is not the day review_due computes from its calendar and recorded runs (the
    scheduled re-research of scripts/register-review.py), or whose calendar names no event after the latest run, and
    in the legal domain a calendar event whose `reads` (the instruments its scan reads) names an unknown entry, one
    twice or one already read;
  - an owning module neither registered nor in the capability registry, an unknown ROADMAP row, a governed row no
    entry names, an entry still planned when every one of its rows is Done, an implemented entry without existing
    evidence or with an unverified codepoint (unless `awaiting_iana` records the dated decision to ship a pinned
    draft's codepoints before IANA lists them; a record on an RFC, without an unverified codepoint, dated after today
    or citing no existing decision fails), a verified codepoint of a registry with a "Recommended" column
    (RFC 9847) that does not record IANA's value, and a pinned entry with a codepoint IANA discourages ("D");
  - in the legal domain: a binding obligation (in force, not past its sunset, and applying to a live scope) without an
    active check; a primary source outside its jurisdiction's official hosts; an entry whose rows are all Done, or
    which is implemented, before its instrument was read in its consolidated text, unless a scan the schedule still
    owes reads it (user decision 2026-11-01: reading follows the review cadence); an interim reading of an instrument
    not yet published (another official source reporting its text) past its recheck day, kept once the instrument
    was read, or off its jurisdiction's official hosts; a scope still planned when its
    rows are Done; a topic without a Turkish entry; an outstanding counsel item (an entry or an export's head
    classification whose counsel is needed and not yet reviewed) that no open counsel review asks about, an open
    review asking about an item whose counsel is not outstanding, and a counsel answer that no answered review records
    (counsel never blocks implementation or a row: it is a dated, named review in `counsel_reviews`); and a rule
    generation (assets/comply/<code>.rules.toml, scripts/gen-comply-rules.py) whose bytes, or whose rules as the
    register now renders them, differ from the digest its review recorded in `rule_generations`, a jurisdiction with
    rules and no reviewed generation, or a record for a jurisdiction without rules;
  - the cryptography of every standards entry (`cryptography`, which an algorithm's class fixes, and each algorithm's
    `key_bits`) and, in the legal domain (COMPLY.1), an export whose cryptography inventory (recomputed by
    scripts/gen-crypto-inventory.py from the build and the standards register) differs from the one its head
    classification record was reviewed against, a head record whose findings do not answer every export-control
    obligation the classification checks, and a release classified before counsel reviewed it;
  - in the legal domain (COMPLY.1), `sanctions_lists`: an official list file that names no entry whose active check
    is the screening, a URL off that entry's jurisdiction's official hosts, an unknown importer format of
    scripts/import-sanctions.py, a search posted to a file's URL or missing from an application's (`post`), a
    malformed delivery host, a maximum age outside the decoder's bound, a record of the
    file read that is incomplete, published after it was read or read after today, and a screening entry with neither
    a list nor a pending reason (or with both); an authored embargo generation whose entry is no screening entry or was
    not read from its primary source, whose destinations are no ISO regions, measures or provisions, or repeat a
    region under one programme, and a screening entry with neither an embargo generation nor a reason (or with both).

  python scripts/check-registers.py [--root <repository root>] [--today YYYY-MM-DD]
"""
import argparse
import collections
import datetime
import hashlib
import importlib.util
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SCHEMA = 'cerid-register/1'
REGISTERS = {'standards': 'cmake/standards-register.json', 'legal': 'cmake/legal-register.json'}
DRAFT_LIFETIME = datetime.timedelta(days=185)
ID = re.compile(r'^[a-z0-9]+(?:[.-][a-z0-9]+)*$')
DATE = re.compile(r'^\d{4}(?:-\d{2}(?:-\d{2})?)?$')
REGISTER_KEYS = {'schema', 'domain', 'about', 'snapshot', 'review', 'governed_rows', 'entries'}
REVIEW_KEYS = {'cadence', 'next', 'lag_days', 'full_every_days', 'calendar', 'runs'}
EVENT_KEYS = {'event', 'day', 'scan', 'verified'}
SCANS = {'light', 'full'}
CAPABILITY_OWNERS = 'cmake/capability-owners.json'
ENTRY_KEYS = {'id', 'title', 'kind', 'state', 'owner', 'rows', 'source', 'review', 'evidence', 'deprecation', 'note'}
STATES = {'implemented', 'planned', 'watch', 'deprecated'}
PINNED = {'implemented', 'planned'}
DOMAINS = {
    'standards': {
        'register_keys': {'checklist'},
        'entry_keys': {'spec', 'codepoints', 'cryptography', 'awaiting_iana'},
        'kinds': {'protocol', 'extension', 'algorithm', 'format', 'guidance'},
    },
    'legal': {
        'register_keys': {'jurisdictions', 'scopes', 'rule_generations', 'crypto_classifications',
                          'counsel_reviews', 'sanctions_lists'},
        'entry_keys': {'topic', 'instrument', 'obligation', 'applies_to', 'check', 'effective', 'sunset', 'counsel',
                       'interim'},
        'kinds': {'obligation', 'user-action'},
    },
}
SPEC_STATUS = {
    'rfc': {'current', 'obsoleted'},
    'draft': {'active', 'iesg', 'rfc-editor', 'expired', 'replaced'},
    'w3c': {'recommendation', 'candidate', 'working-draft'},
    'nist': {'final', 'draft', 'withdrawn'},
    'paper': {'published', 'withdrawn'},
    'freedesktop': {'draft', 'stable', 'withdrawn'},
    'tcg': {'published', 'review', 'withdrawn'},
    'oasis': {'published', 'committee', 'withdrawn'},
    'cerid': {'design', 'stable'},
}
# The specification kinds whose records the snapshot holds (the RFC Editor's and the datatracker's): an entry of these
# is read no later than the snapshot it is checked against; any other is read from its own body's page, up to today.
SNAPSHOT_TYPES = {'rfc', 'draft'}
HELD_DRAFT = {'iesg', 'rfc-editor'}
# The IANA registries with a "Recommended" column that the register holds codepoints of (RFC 9847, section 3): Y
# (recommended), N (not evaluated or of limited applicability) or D (discouraged).
RECOMMENDED_REGISTRIES = {'TLS Supported Groups', 'TLS SignatureScheme', 'TLS ExtensionType Values'}
RECOMMENDED = {'Y', 'N', 'D'}
# The legal domain: every topic but the platform and store policies holds a Turkish entry (Turkish law is a
# first-class jurisdiction, never omitted).
TOPICS = {'privacy', 'children', 'security', 'accessibility', 'export-control', 'ai', 'online-safety', 'consumer',
          'age-rating', 'intellectual-property', 'communications', 'tax', 'payments', 'e-signature', 'platform'}
TURKEY = 'TR'
TOPICS_WITHOUT_JURISDICTION = {'platform'}
INSTRUMENT_KEYS = {'name', 'article', 'type', 'jurisdiction', 'primary', 'consolidated'}
INSTRUMENT_TYPES = {'law', 'regulation', 'directive', 'by-law', 'decision', 'executive-order', 'determination',
                    'resolution', 'code-of-practice', 'guidance', 'treaty', 'policy', 'licence'}
# A resolution is the Security Council's, named by its number and year; read, its version names its symbol.
UN_RESOLUTION_NAME = re.compile(r'Security Council resolution ([1-9]\d*) \((\d{4})\)')
JURISDICTION = re.compile(r'^(?:[A-Z]{2}(?:-[A-Z0-9]{1,3})?|INT|PLATFORM)$')
HOST = re.compile(r'^[a-z0-9-]+(?:\.[a-z0-9-]+)+$')
SHA256 = re.compile(r'^[0-9a-f]{64}$')
# An instrument adopted but not yet published (a Security Council resolution before the UN releases its text) is read
# in the interim from another primary source of its jurisdiction that reports its operative text (the UN's own press
# release), for at most INTERIM_DAYS: by its recheck day the instrument's own text is read and the interim dropped.
INTERIM_KEYS = {'source', 'document', 'read', 'sha256', 'recheck'}
INTERIM_DAYS = 31
SCOPE_KINDS = {'product', 'flow', 'channel'}
SCOPE_STATES = {'planned', 'live'}
CHECK_STATES = {'active', 'planned'}
COUNSEL_REVIEW_KEYS = {'id', 'title', 'opened', 'answered', 'questions'}
COUNSEL_TARGETS = ('entry', 'classification')

_spec = importlib.util.spec_from_file_location('check_master_plan', Path(__file__).resolve().parent /
                                               'check-master-plan.py')
_plan = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(_plan)
_spec = importlib.util.spec_from_file_location('gen_comply_rules', Path(__file__).resolve().parent /
                                               'gen-comply-rules.py')
_rules = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(_rules)
_spec = importlib.util.spec_from_file_location('gen_crypto_inventory', Path(__file__).resolve().parent /
                                               'gen-crypto-inventory.py')
_inventory = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(_inventory)
_ids = _inventory._ids
_spec = importlib.util.spec_from_file_location('import_sanctions', Path(__file__).resolve().parent /
                                               'import-sanctions.py')
_sanctions = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(_sanctions)
SANCTIONS_LIST_KEYS = {'entry', 'title', 'format', 'url', 'post', 'delivery', 'max_age_days', 'read'}
SANCTIONS_READ_KEYS = {'day', 'published', 'bytes', 'sha256', 'parties'}
SCREENING_CHECK = 'tests/foundation/comply/test_sanctions.cpp'
PUBLISHED = re.compile(r'^\d{4}-\d{2}-\d{2}(?:T\d{2}:\d{2}:\d{2}Z)?$')
MAX_LIST_AGE_DAYS = _sanctions.MAX_LIST_AGE_DAYS  # crd::comply::kMaxListAgeDays


def parse_day(text):
    """The first day of a YYYY, YYYY-MM or YYYY-MM-DD period, or None when the text is not one."""
    if not isinstance(text, str) or not DATE.match(text):
        return None
    parts = [int(part) for part in text.split('-')] + [1, 1]
    try:
        return datetime.date(parts[0], parts[1], parts[2])
    except ValueError:
        return None


def draft_expiry(posted):
    """The earliest day a draft posted in this period expires (185 days after posting), or None."""
    day = parse_day(posted)
    return day + DRAFT_LIFETIME if day else None


def review_due(review):
    """(day, scan, reason) of the next review a well-formed schedule owes, whichever comes first: a scan `lag_days`
    after each calendar event no recorded run has covered yet (a run covers the events up to its day), a full
    re-research `full_every_days` after the latest full run, and a full re-research `lag_days` after a light run
    that found a pinned entry's status changed (its `triggers`) since then."""
    lag = datetime.timedelta(days=review['lag_days'])
    runs = [(parse_day(run['day']), run) for run in review['runs']]
    latest = max(day for day, _ in runs)
    latest_full = max(day for day, run in runs if run['scan'] == 'full')
    candidates = [(latest_full + datetime.timedelta(days=review['full_every_days']), 'full',
                   f'the yearly full re-research after {latest_full}')]
    for event in review['calendar']:
        if parse_day(event['day']) > latest:
            candidates.append((parse_day(event['day']) + lag, event['scan'], f'{event["event"]} ({event["day"]})'))
    for day, run in owed_runs(review):
        candidates.append((day + lag, 'full', f'the status changes the {day} scan found '
                           f'({", ".join(run["triggers"])})'))
    return min(candidates, key=lambda candidate: candidate[0])


def owed_runs(review):
    """[(day, run)] of the light runs with triggers that no full run has followed: each owes a full re-research,
    which reads the documents its triggering entries pin (scripts/register-review.py plan --scan full)."""
    runs = [(parse_day(run['day']), run) for run in review['runs']]
    latest_full = max(day for day, run in runs if run['scan'] == 'full')
    return [(day, run) for day, run in runs if run['scan'] == 'light' and run['triggers'] and day > latest_full]


def scheduled_reads(review):
    """The entries whose instruments a scan the schedule still owes reads: the `reads` of every calendar event after
    the latest run (a run covers the events up to its day). Empty for a malformed schedule, which review_errors
    names."""
    try:
        latest = max(parse_day(run['day']) for run in review['runs'])
        return {entry_id for event in review['calendar'] if parse_day(event['day']) > latest
                for entry_id in event.get('reads', [])}
    except (KeyError, TypeError, ValueError):
        return set()


class Context:
    """What an entry is judged against: the ROADMAP rows with their states, the owning modules (registered, or
    named by the capability registry, cmake/capability-owners.json, when a row will create them) and today."""

    def __init__(self, root, today):
        self.root = root
        self.today = today
        rows = _plan.parse_rows((root / 'docs/ROADMAP.md').read_text(encoding='utf-8'))
        self.rows = {name.lower(): cells[2] for name, cells in rows}
        self.owners = _plan.registered_modules((root / 'CMakeLists.txt').read_text(encoding='utf-8'))
        capabilities = json.loads((root / CAPABILITY_OWNERS).read_text(encoding='utf-8'))['capabilities']
        self.owners |= {capability['owner'] for capability in capabilities}

    def row_state(self, row):
        return self.rows.get(row.lower()) if isinstance(row, str) else None


def date_errors(where, key, value, required=True):
    if value is None and not required:
        return []
    day = parse_day(value)
    if day is None or len(value) != 10:
        return [f'{where}: {key} must be a YYYY-MM-DD date, not {value!r}']
    return []


def reference_errors(where, key, ref, root):
    """A repository path, optionally with an #anchor that its Markdown defines as an id."""
    path, _, anchor = ref.partition('#')
    target = root / path
    if not path or not target.exists():
        return [f'{where}: {key} {path!r} does not exist']
    if anchor and target.suffix == '.md' and f'id="{anchor}"' not in target.read_text(encoding='utf-8'):
        return [f'{where}: {key} {path} has no anchor {anchor!r}']
    return []


def spec_errors(where, entry, context):
    spec = entry.get('spec')
    if not isinstance(spec, dict):
        return [f'{where}: spec must be an object']
    errors = []
    kind = spec.get('type')
    if kind not in SPEC_STATUS:
        return [f'{where}: spec.type must be one of {sorted(SPEC_STATUS)}, not {kind!r}']
    unknown = set(spec) - {'type', 'ref', 'revision', 'posted', 'status', 'obsoleted_by', 'added'}
    if unknown:
        errors.append(f'{where}: spec has unknown keys {sorted(unknown)}')
    if not isinstance(spec.get('ref'), str) or not spec['ref']:
        errors.append(f'{where}: spec.ref names the document')
    status = spec.get('status')
    if status not in SPEC_STATUS[kind]:
        errors.append(f'{where}: spec.status of a {kind} must be one of {sorted(SPEC_STATUS[kind])}, not {status!r}')
    if spec.get('posted') is not None and parse_day(spec['posted']) is None:
        errors.append(f'{where}: spec.posted must be YYYY, YYYY-MM or YYYY-MM-DD, not {spec["posted"]!r}')
    elif parse_day(spec.get('posted')) and parse_day(spec['posted']) > context.today:
        errors.append(f'{where}: spec.posted {spec["posted"]} is after today')
    obsoleted_by = spec.get('obsoleted_by', [])
    if not isinstance(obsoleted_by, list) or (status == 'obsoleted') != bool(obsoleted_by):
        errors.append(f'{where}: spec.obsoleted_by lists the replacing documents exactly when the status is obsoleted')
    pinned = entry.get('state') in PINNED
    if kind == 'draft' and pinned:
        if not spec.get('revision') or not spec.get('posted'):
            errors.append(f'{where}: a pinned draft names its revision and posted date')
        elif status in {'expired', 'replaced'}:
            errors.append(f'{where}: pinned draft {spec.get("ref")}-{spec["revision"]} is {status} in the snapshot; '
                          'pin its successor or refresh the snapshot')
        elif status not in HELD_DRAFT and draft_expiry(spec['posted']) <= context.today:
            errors.append(f'{where}: pinned draft {spec.get("ref")}-{spec["revision"]} (posted {spec["posted"]}) '
                          f'expired on {draft_expiry(spec["posted"])}; refresh the snapshot or pin its successor')
    if kind == 'rfc' and pinned and status == 'obsoleted':
        errors.append(f'{where}: pinned {spec.get("ref")} is obsoleted by {", ".join(obsoleted_by)} in the snapshot; '
                      'pin the replacement')
    if pinned and status == 'withdrawn':
        errors.append(f'{where}: pinned {spec.get("ref")} is withdrawn in the snapshot; pin its successor or stop '
                      'implementing it')
    return errors


def codepoint_errors(where, entry):
    codepoints = entry.get('codepoints', [])
    if not isinstance(codepoints, list):
        return [f'{where}: codepoints must be a list']
    errors = []
    for index, point in enumerate(codepoints):
        if not isinstance(point, dict) or \
                set(point) - {'registry', 'name', 'value', 'verified', 'key_bits', 'recommended'} or \
                not all(isinstance(point.get(key), str) and point[key] for key in ('registry', 'name', 'value')):
            errors.append(f'{where}: codepoint {index} has a registry, a name, a value and an optional verified flag')
            continue
        if entry.get('state') == 'implemented' and point.get('verified') is False and 'awaiting_iana' not in entry:
            errors.append(f'{where}: implemented with the unverified codepoint {point["name"]} = {point["value"]}; '
                          'verify it against the IANA registry first, or record awaiting_iana when the pinned draft '
                          'assigns it and IANA has not yet')
        errors += recommended_errors(where, entry, point)
        key_bits = point.get('key_bits')
        if point['registry'] != _ids.ALGORITHMS:
            if key_bits is not None:
                errors.append(f'{where}: codepoint {point["name"]} names an algorithm\'s key_bits outside the '
                              f'{_ids.ALGORITHMS} registry')
        elif not isinstance(key_bits, list) or not key_bits or \
                not all(type(bits) is int and bits > 0 for bits in key_bits):
            errors.append(f'{where}: algorithm {point["name"]} names key_bits, the key length of each component in '
                          'bits (the cryptography inventory states them)')
    return errors


def awaiting_iana_errors(where, entry, context):
    """`awaiting_iana`: the dated decision to implement the codepoints a pinned draft assigns before IANA lists them
    (user order 2026-11-03). It needs a draft, at least one unverified IANA codepoint, a day not after today and an
    existing decision; scripts/register-review.py drops it when IANA confirms the last of them and proposes the switch
    when IANA assigns other values."""
    record = entry.get('awaiting_iana')
    if record is None:
        return []
    if not isinstance(record, dict) or set(record) != {'recorded', 'decision'} or \
            not isinstance(record.get('decision'), str):
        return [f'{where}: awaiting_iana has recorded (YYYY-MM-DD) and decision (a repository document#anchor)']
    errors = date_errors(where, 'awaiting_iana.recorded', record['recorded'])
    if not errors and parse_day(record['recorded']) > context.today:
        errors.append(f'{where}: awaiting_iana.recorded {record["recorded"]} is after today')
    errors += reference_errors(where, 'awaiting_iana.decision', record['decision'], context.root)
    if not isinstance(entry.get('spec'), dict) or entry['spec'].get('type') != 'draft':
        errors.append(f'{where}: awaiting_iana is for the codepoints a pinned draft assigns; an RFC\'s are IANA\'s')
    codepoints = entry.get('codepoints') if isinstance(entry.get('codepoints'), list) else []
    if not any(isinstance(point, dict) and point.get('verified') is False and
               not str(point.get('registry', '')).startswith('Cerid ') for point in codepoints):
        errors.append(f'{where}: awaiting_iana with no unverified IANA codepoint; IANA confirmed them, drop it')
    return errors


def recommended_errors(where, entry, point):
    """IANA's "Recommended" value of a codepoint (RFC 9847): recorded for every verified codepoint of a registry
    with the column and never elsewhere, and never "D" (discouraged) for an entry Cerid implements or plans."""
    recommended = point.get('recommended')
    if point['registry'] not in RECOMMENDED_REGISTRIES:
        if recommended is None:
            return []
        return [f'{where}: codepoint {point["name"]} records a Recommended value, which the {point["registry"]} '
                'registry has no column for']
    if recommended is None:
        if point.get('verified') is False:
            return []
        return [f'{where}: the verified codepoint {point["name"]} does not record IANA\'s Recommended value (Y, N or '
                'D, RFC 9847); scripts/register-review.py records it']
    if recommended not in RECOMMENDED:
        return [f'{where}: codepoint {point["name"]} has Recommended {recommended!r}, not Y, N or D']
    if recommended == 'D' and entry.get('state') in PINNED:
        return [f'{where}: IANA discourages {point["name"]} (Recommended "D"); drop it from the entry or deprecate '
                'the entry']
    return []


def cryptography_errors(where, entry):
    """The cryptographic functions the entry performs, in canonical order (empty when none); an algorithm's class
    fixes functions its entry must declare, so the cryptography inventory cannot miss one."""
    functions = entry.get('cryptography')
    if not isinstance(functions, list) or any(name not in _ids.CRYPTO_FUNCTIONS for name in functions) or \
            functions != [name for name in _ids.CRYPTO_FUNCTIONS if name in functions]:
        return [f'{where}: cryptography lists the functions it performs, each once in the order '
                f'{", ".join(_ids.CRYPTO_FUNCTIONS)} (empty when none)']
    errors = []
    for point in entry.get('codepoints') or []:
        if not isinstance(point, dict) or point.get('registry') != _ids.ALGORITHMS:
            continue
        value = point.get('value')
        algorithm_class = _ids.ALGORITHM_CLASSES.get(int(value, 16) >> 8) \
            if isinstance(value, str) and re.fullmatch(r'0x[0-9A-Fa-f]{4}', value) else None
        if algorithm_class is None:
            errors.append(f'{where}: algorithm {point.get("name")} = {value!r} is not in a class of the Cerid '
                          'algorithm identifiers')
            continue
        missing = [name for name in algorithm_class[2] if name not in functions]
        if missing:
            errors.append(f'{where}: algorithm {point.get("name")} ({algorithm_class[1]}) performs '
                          f'{", ".join(missing)}, which cryptography does not name')
    return errors


def in_force(entry, today):
    """Whether a legal entry's instrument applies on this day: effective, and not past its sunset."""
    effective, sunset = parse_day(entry.get('effective')), parse_day(entry.get('sunset'))
    return bool(effective) and effective <= today and not (sunset and sunset <= today)


def live_scopes(entry, register):
    """The scopes this legal entry applies to that are live: a product shipped, a flow leaving a machine, a channel
    in use."""
    live = {scope['id'] for scope in register.get('scopes') or [] if isinstance(scope, dict) and
            scope.get('state') == 'live'}
    return [scope for scope in entry.get('applies_to') or [] if scope in live]


def host_of(url):
    match = re.match(r'^https://([^/?#:]+)', url) if isinstance(url, str) else None
    return match.group(1).lower() if match else None


def instrument_errors(where, entry, register, context):
    """The instrument: its name, article, type and jurisdiction, an https primary source on one of the jurisdiction's
    official hosts, and the consolidated version once read (its version, day and the SHA-256 of the text read)."""
    instrument = entry.get('instrument')
    if not isinstance(instrument, dict) or set(instrument) != INSTRUMENT_KEYS:
        return [f'{where}: instrument has {", ".join(sorted(INSTRUMENT_KEYS))}']
    errors = []
    for key in ('name', 'article'):
        if not isinstance(instrument[key], str) or not instrument[key]:
            errors.append(f'{where}: instrument.{key} is required')
    if instrument['type'] not in INSTRUMENT_TYPES:
        errors.append(f'{where}: instrument.type must be one of {sorted(INSTRUMENT_TYPES)}')
    jurisdictions = register.get('jurisdictions') if isinstance(register.get('jurisdictions'), dict) else {}
    jurisdiction = jurisdictions.get(instrument['jurisdiction'])
    host = host_of(instrument['primary'])
    if not isinstance(jurisdiction, dict):
        errors.append(f'{where}: jurisdiction {instrument["jurisdiction"]!r} is not in the register\'s jurisdictions')
    elif host is None:
        errors.append(f'{where}: instrument.primary must be an https URL, not {instrument["primary"]!r}')
    elif not any(host == official or host.endswith('.' + official) for official in jurisdiction.get('hosts', [])):
        errors.append(f'{where}: primary source host {host} is not an official host of {instrument["jurisdiction"]} '
                      f'({", ".join(jurisdiction.get("hosts", []))}); cite the official journal or regulator')
    consolidated = instrument['consolidated']
    named = UN_RESOLUTION_NAME.match(instrument['name']) if isinstance(instrument['name'], str) else None
    if instrument['type'] == 'resolution' and named is None:
        errors.append(f'{where}: a resolution is named "Security Council resolution <number> (<year>)"')
    elif named and isinstance(consolidated, dict) and isinstance(consolidated.get('version'), str) and \
            not consolidated['version'].startswith(f'S/RES/{named[1]} ({named[2]}) '):
        errors.append(f'{where}: read as {consolidated["version"]!r}, which is not {named[0]}')
    if consolidated is not None:
        if not isinstance(consolidated, dict) or set(consolidated) != {'version', 'read', 'sha256'} or \
                not isinstance(consolidated.get('version'), str) or not consolidated['version'] or \
                not isinstance(consolidated.get('sha256'), str) or not SHA256.match(consolidated['sha256']):
            errors.append(f'{where}: instrument.consolidated is null until read, then version, read and the sha256 '
                          'of the text read')
        else:
            errors += date_errors(where, 'instrument.consolidated.read', consolidated['read'])
            if parse_day(consolidated['read']) and parse_day(consolidated['read']) > context.today:
                errors.append(f'{where}: instrument.consolidated.read {consolidated["read"]} is after today')
            if isinstance(entry.get('source'), dict) and entry['source'].get('verified') is not True:
                errors.append(f'{where}: the consolidated text was read, so the source is verified')
            if host and re.fullmatch(r'https://[^/?#]+/?', instrument['primary']):
                errors.append(f'{where}: the consolidated text was read, so instrument.primary cites the '
                              'instrument\'s own document, not the home page of its journal or regulator')
    return errors


def interim_errors(where, entry, register, context):
    """An interim reading (INTERIM_KEYS): an https source on an official host of the instrument's jurisdiction, the
    document its reader named, the day read and the SHA-256 of the bytes read, and a recheck day at most INTERIM_DAYS
    after it. It holds only while the instrument's own text is unread, and fails once its recheck day has passed."""
    interim = entry.get('interim')
    if interim is None:
        return []
    if not isinstance(interim, dict) or set(interim) != INTERIM_KEYS or \
            not all(isinstance(interim.get(key), str) and interim[key] for key in INTERIM_KEYS):
        return [f'{where}: interim has {", ".join(sorted(INTERIM_KEYS))}, each a text']
    errors = date_errors(where, 'interim.read', interim['read']) + date_errors(where, 'interim.recheck',
                                                                               interim['recheck'])
    if not SHA256.match(interim['sha256']):
        errors.append(f'{where}: interim.sha256 is the SHA-256 of the bytes read')
    instrument = entry.get('instrument') if isinstance(entry.get('instrument'), dict) else {}
    jurisdiction = (register.get('jurisdictions') or {}).get(instrument.get('jurisdiction'))
    host = host_of(interim['source'])
    if host is None or not isinstance(jurisdiction, dict) or \
            not any(host == official or host.endswith('.' + official) for official in jurisdiction.get('hosts', [])):
        errors.append(f'{where}: interim.source {interim["source"]!r} is no https URL on an official host of '
                      f'{instrument.get("jurisdiction")}')
    if instrument.get('consolidated') is not None:
        errors.append(f'{where}: {instrument.get("name")} was read in its own text, so drop the interim reading')
    read, recheck = parse_day(interim['read']), parse_day(interim['recheck'])
    if read and read > context.today:
        errors.append(f'{where}: interim.read {interim["read"]} is after today')
    if read and recheck and not read < recheck <= read + datetime.timedelta(days=INTERIM_DAYS):
        errors.append(f'{where}: interim.recheck {interim["recheck"]} is 1 to {INTERIM_DAYS} days after it was read '
                      f'({interim["read"]})')
    elif recheck and recheck < context.today:
        errors.append(f'{where}: the interim reading of {instrument.get("name")} ({interim["document"]}) lapsed on '
                      f'{interim["recheck"]}; read the instrument itself (scripts/register-review.py read)')
    return errors


def check_errors(where, check, context):
    """The check that proves the obligation: active (it exists in the tree and runs, so CI fails when it fails) or
    planned (its ref is the ROADMAP row that adds it)."""
    if not isinstance(check, dict) or set(check) != {'ref', 'name', 'state'} or \
            not all(isinstance(check.get(key), str) and check[key] for key in ('ref', 'name')):
        return [f'{where}: check has ref, name and state']
    if check['state'] not in CHECK_STATES:
        return [f'{where}: check.state must be one of {sorted(CHECK_STATES)}']
    errors = reference_errors(where, 'check', check['ref'], context.root)
    on_roadmap = check['ref'].partition('#')[0] == 'docs/ROADMAP.md'
    if check['state'] == 'planned' and not on_roadmap:
        errors.append(f'{where}: a planned check cites the ROADMAP row that adds it (docs/ROADMAP.md#slice-...)')
    elif check['state'] == 'active' and on_roadmap:
        errors.append(f'{where}: an active check cites the test, script or step that runs it, not the ROADMAP')
    return errors


def legal_entry_errors(where, entry, register, context):
    errors = []
    if entry.get('topic') not in TOPICS:
        errors.append(f'{where}: topic must be one of {sorted(TOPICS)}')
    errors += instrument_errors(where, entry, register, context)
    errors += interim_errors(where, entry, register, context)
    if not isinstance(entry.get('obligation'), str) or not entry['obligation']:
        errors.append(f'{where}: obligation states the duty in plain words')
    scopes = {scope.get('id') for scope in register.get('scopes') or [] if isinstance(scope, dict)}
    applies_to = entry.get('applies_to')
    if not isinstance(applies_to, list) or not applies_to:
        errors.append(f'{where}: applies_to names the products, data flows and channels it governs')
    else:
        unknown = [scope for scope in applies_to if scope not in scopes]
        if unknown:
            errors.append(f'{where}: applies_to names unknown scopes {unknown}')
    errors += check_errors(where, entry.get('check'), context)
    state = entry.get('state')
    effective_text = entry.get('effective')
    if effective_text is None and state in PINNED:
        errors.append(f'{where}: a pinned obligation names its effective date')
    elif effective_text is not None and parse_day(effective_text) is None:
        errors.append(f'{where}: effective must be YYYY, YYYY-MM or YYYY-MM-DD (the first day of a period counts), '
                      f'not {effective_text!r}')
    errors += date_errors(where, 'sunset', entry.get('sunset'), required=False)
    effective, sunset = parse_day(entry.get('effective')), parse_day(entry.get('sunset'))
    if effective and sunset and sunset <= effective:
        errors.append(f'{where}: sunset {entry["sunset"]} is not after effective {entry["effective"]}')
    counsel = entry.get('counsel')
    if not isinstance(counsel, dict) or set(counsel) != {'needed', 'reviewed'} or \
            not isinstance(counsel.get('needed'), bool):
        errors.append(f'{where}: counsel has needed (true when interpretation needs counsel) and reviewed (its day)')
        counsel = {'needed': False, 'reviewed': None}
    else:
        errors += date_errors(where, 'counsel.reviewed', counsel['reviewed'], required=False)
        if parse_day(counsel['reviewed']) and parse_day(counsel['reviewed']) > context.today:
            errors.append(f'{where}: counsel.reviewed {counsel["reviewed"]} is after today')
        if counsel['reviewed'] and not counsel['needed']:
            errors.append(f'{where}: counsel.reviewed records the review a needed flag asked for')
    if errors:
        return errors
    check = entry['check']
    read = entry['instrument']['consolidated'] is not None
    owed = not read and entry.get('id') in scheduled_reads(register.get('review'))
    if state in PINNED and sunset and sunset <= context.today:
        errors.append(f'{where}: {entry["instrument"]["name"]} ended on {entry["sunset"]}; mark the entry deprecated')
    live = live_scopes(entry, register)
    if state in PINNED and live and in_force(entry, context.today) and check['state'] != 'active':
        errors.append(f'{where}: binding since {entry["effective"]} on the live '
                      f'{", ".join(live)} without an active check; land {check["name"]} first')
    if state == 'implemented':
        if check['state'] != 'active':
            errors.append(f'{where}: implemented, so its check is active')
        if not read and not owed:
            errors.append(f'{where}: implemented before {entry["instrument"]["name"]} was read in its consolidated '
                          'text from the primary source, and no scan still owed reads it')
    rows = entry.get('rows') or []
    if not read and not owed and rows and all(context.row_state(row) == 'Done' for row in rows):
        errors.append(f'{where}: every row ({", ".join(rows)}) is Done, but {entry["instrument"]["name"]} was never '
                      'read in its consolidated text from the primary source, and no scan still owed reads it')
    return errors


def entry_errors(entry, domain, register, context):
    where = f'{domain} entry {entry.get("id", "?")}'
    rules = DOMAINS[domain]
    errors = []
    unknown = set(entry) - ENTRY_KEYS - rules['entry_keys']
    if unknown:
        errors.append(f'{where}: unknown keys {sorted(unknown)}')
    if not isinstance(entry.get('id'), str) or not ID.match(entry['id']):
        errors.append(f'{where}: id must be lower-case dotted words')
    if not isinstance(entry.get('title'), str) or not entry['title']:
        errors.append(f'{where}: title is required')
    if entry.get('kind') not in rules['kinds']:
        errors.append(f'{where}: kind must be one of {sorted(rules["kinds"])}')
    state = entry.get('state')
    if state not in STATES:
        errors.append(f'{where}: state must be one of {sorted(STATES)}')
    owner = entry.get('owner')
    if owner not in context.owners:
        errors.append(f'{where}: owner {owner!r} is neither a registered module nor an owner of {CAPABILITY_OWNERS}')
    rows = entry.get('rows')
    if not isinstance(rows, list) or not rows:
        errors.append(f'{where}: rows names the ROADMAP rows that implement it')
        rows = []
    for row in rows:
        if context.row_state(row) is None:
            errors.append(f'{where}: unknown ROADMAP row {row!r}')
    if state == 'planned' and rows and all(context.row_state(row) == 'Done' for row in rows):
        errors.append(f'{where}: every row ({", ".join(rows)}) is Done; mark it implemented with its evidence')
    source = entry.get('source')
    if not isinstance(source, dict) or set(source) != {'ref', 'read', 'verified'} or \
            not isinstance(source.get('ref'), str) or not isinstance(source.get('verified'), bool):
        errors.append(f'{where}: source has ref, read (YYYY-MM-DD) and verified')
    else:
        errors += date_errors(where, 'source.read', source['read'])
        read = parse_day(source['read'])
        snapshot = parse_day(register.get('snapshot', {}).get('date'))
        added = entry.get('spec', {}).get('added') if isinstance(entry.get('spec'), dict) else None
        if added is not None and (added != source['read'] or not snapshot or
                                  (parse_day(added) or snapshot) <= snapshot):
            errors.append(f'{where}: spec.added is the day an entry joined after the snapshot, and its source.read')
        # An entry added since the snapshot was read from its own page that day; the next refresh takes it over.
        in_snapshot = isinstance(entry.get('spec'), dict) and entry['spec'].get('type') in SNAPSHOT_TYPES and \
            added is None
        if read and (read > context.today or (in_snapshot and snapshot and read > snapshot)):
            errors.append(f'{where}: source.read {source["read"]} is after the snapshot or today')
        errors += reference_errors(where, 'source', source['ref'], context.root)
    errors += date_errors(where, 'review', entry.get('review'))
    if parse_day(entry.get('review')) and parse_day(entry['review']) < context.today:
        errors.append(f'{where}: review was due on {entry["review"]}')
    errors += date_errors(where, 'deprecation', entry.get('deprecation'), required=False)
    if state == 'deprecated' and not entry.get('deprecation'):
        errors.append(f'{where}: a deprecated entry names its deprecation date')
    evidence = entry.get('evidence', [])
    if not isinstance(evidence, list):
        errors.append(f'{where}: evidence must be a list of repository paths')
        evidence = []
    if state == 'implemented' and not evidence:
        errors.append(f'{where}: an implemented entry names its evidence (tests, interop records)')
    for path in evidence:
        if not isinstance(path, str):
            errors.append(f'{where}: evidence {path!r} is not a repository path')
        else:
            errors += reference_errors(where, 'evidence', path, context.root)
    if domain == 'standards':
        errors += spec_errors(where, entry, context)
        errors += codepoint_errors(where, entry)
        errors += awaiting_iana_errors(where, entry, context)
        errors += cryptography_errors(where, entry)
    elif domain == 'legal':
        errors += legal_entry_errors(where, entry, register, context)
    return errors


def checklist_errors(register, context):
    """RFC 7696 items: each names its mechanism and rows; once every row is Done it names its evidence."""
    errors = []
    items = register.get('checklist')
    if not isinstance(items, list) or not items:
        return ['standards register: checklist holds the RFC 7696 agility items']
    for item in items:
        where = f'checklist {item.get("section", "?")}'
        if set(item) != {'section', 'item', 'mechanism', 'rows', 'evidence'}:
            errors.append(f'{where}: has section, item, mechanism, rows and evidence')
            continue
        unknown = [row for row in item['rows'] if context.row_state(row) is None]
        if not item['rows'] or unknown:
            errors.append(f'{where}: names known ROADMAP rows (unknown: {unknown})')
        elif all(context.row_state(row) == 'Done' for row in item['rows']) and not item['evidence']:
            errors.append(f'{where}: every row is Done; name the evidence')
        for path in item['evidence']:
            errors += reference_errors(where, 'evidence', path, context.root)
    return errors


def jurisdiction_errors(register):
    """The jurisdictions table: a code (ISO 3166 alpha-2 with an optional subdivision, INT for treaties and
    international bodies, PLATFORM for platform and store policies) to its name and official primary-source hosts;
    Turkey is always present."""
    jurisdictions = register.get('jurisdictions')
    if not isinstance(jurisdictions, dict) or TURKEY not in jurisdictions:
        return [f'legal register: jurisdictions maps codes to their official hosts and includes {TURKEY}']
    errors = []
    for code, jurisdiction in jurisdictions.items():
        if not JURISDICTION.match(code):
            errors.append(f'legal register: jurisdiction code {code!r} is ISO 3166 (optionally -subdivision), INT '
                          'or PLATFORM')
        if not isinstance(jurisdiction, dict) or set(jurisdiction) != {'name', 'hosts'} or \
                not isinstance(jurisdiction.get('name'), str) or not isinstance(jurisdiction.get('hosts'), list) or \
                not jurisdiction['hosts'] or \
                not all(isinstance(host, str) and HOST.match(host) for host in jurisdiction['hosts']):
            errors.append(f'legal register: jurisdiction {code} has a name and its official hosts (lower case)')
    return errors


def scope_errors(register, context):
    """The products, data flows and channels obligations apply to. A scope turns live when what it names ships or
    leaves a machine, which each of its rows does on its own; a scope still planned once any of its rows is Done
    fails, so a binding obligation cannot hide behind a stale scope."""
    scopes = register.get('scopes')
    if not isinstance(scopes, list) or not scopes:
        return ['legal register: scopes lists the products, data flows and channels the obligations apply to']
    errors = []
    seen = set()
    for scope in scopes:
        if not isinstance(scope, dict) or set(scope) != {'id', 'kind', 'title', 'state', 'rows', 'evidence'}:
            errors.append('legal register: a scope has id, kind, title, state, rows and evidence')
            continue
        where = f'legal scope {scope["id"]}'
        if not isinstance(scope['id'], str) or not ID.match(scope['id']) or scope['id'] in seen:
            errors.append(f'{where}: id is unique lower-case dotted words')
        seen.add(scope['id'])
        if scope['kind'] not in SCOPE_KINDS or scope['state'] not in SCOPE_STATES or \
                not isinstance(scope['title'], str) or not scope['title']:
            errors.append(f'{where}: kind is one of {sorted(SCOPE_KINDS)}, state one of {sorted(SCOPE_STATES)}, '
                          'with a title')
        rows = scope['rows'] if isinstance(scope['rows'], list) else []
        unknown = [row for row in rows if context.row_state(row) is None]
        if not rows or unknown:
            errors.append(f'{where}: rows names the ROADMAP rows that make it live (unknown: {unknown})')
        elif scope['state'] == 'planned' and any(context.row_state(row) == 'Done' for row in rows):
            done = [row for row in rows if context.row_state(row) == 'Done']
            errors.append(f'{where}: {", ".join(done)} is Done, so it is live; mark it live with its evidence')
        evidence = scope['evidence'] if isinstance(scope['evidence'], list) else None
        if evidence is None or (scope['state'] == 'live' and not evidence):
            errors.append(f'{where}: a live scope names the evidence that it shipped')
        for path in evidence or []:
            errors += reference_errors(where, 'evidence', path, context.root)
    return errors


def topic_errors(entries):
    """Turkish law is never omitted: every topic the register holds, the platform policies aside, has a TR entry."""
    topics = {entry.get('topic') for entry in entries if isinstance(entry, dict)}
    turkish = {entry.get('topic') for entry in entries if isinstance(entry, dict) and
               isinstance(entry.get('instrument'), dict) and entry['instrument'].get('jurisdiction') == TURKEY}
    missing = sorted(topic for topic in topics - turkish - TOPICS_WITHOUT_JURISDICTION if topic in TOPICS)
    return [f'legal register: topic {topic} has no Turkish ({TURKEY}) entry' for topic in missing]


def calendar_read_errors(where, domain, event, entries):
    """An event's `reads`: the legal instruments not yet read in their consolidated text that its scan reads, each
    once; recording a reading drops the entry (scripts/register-review.py read)."""
    name = f'{where}: calendar {event["event"]}'
    reads = event['reads']
    if domain != 'legal':
        return [f'{name}: reads names the instruments a legal scan reads; a standards scan reads every record']
    if not isinstance(reads, list) or not reads or not all(isinstance(entry_id, str) for entry_id in reads) or \
            len(set(reads)) != len(reads):
        return [f'{name}: reads lists the entries whose instruments the scan reads, each once']
    instruments = {entry.get('id'): entry.get('instrument') for entry in entries if isinstance(entry, dict)}
    errors = []
    for entry_id in reads:
        instrument = instruments.get(entry_id)
        if not isinstance(instrument, dict):
            errors.append(f'{name}: reads {entry_id}, which is no instrument of the register')
        elif instrument.get('consolidated') is not None:
            errors.append(f'{name}: reads {entry_id}, whose text was read; drop it')
    return errors


def review_errors(where, domain, review, entries, context):
    """The schedule: a calendar of the events after which a scan is owed (in the legal domain, with the instruments
    its scan reads), the recorded runs (the first full research included) and `next`, which must be the day
    review_due computes and not be past."""
    if not isinstance(review, dict) or set(review) != REVIEW_KEYS:
        return [f'{where}: review has {", ".join(sorted(REVIEW_KEYS))}']
    errors = date_errors(where, 'review.next', review['next'])
    for key in ('lag_days', 'full_every_days'):
        if not isinstance(review[key], int) or isinstance(review[key], bool) or review[key] <= 0:
            errors.append(f'{where}: review.{key} is a positive number of days')
    calendar, runs = review['calendar'], review['runs']
    if not isinstance(calendar, list) or not calendar or not isinstance(runs, list) or not runs:
        return errors + [f'{where}: review.calendar and review.runs are non-empty lists']
    previous = None
    for event in calendar:
        if not isinstance(event, dict) or set(event) - {'reads'} != EVENT_KEYS or \
                not isinstance(event.get('event'), str) or event.get('scan') not in SCANS or \
                not isinstance(event.get('verified'), bool):
            errors.append(f'{where}: a calendar event has event, day, scan (light or full) and verified, and in the '
                          'legal domain may name the instruments its scan reads')
            continue
        if 'reads' in event:
            errors += calendar_read_errors(where, domain, event, entries)
        errors += date_errors(where, f'calendar {event["event"]} day', event['day'])
        if previous and parse_day(event['day']) and parse_day(event['day']) <= previous:
            errors.append(f'{where}: calendar events are in strictly increasing day order ({event["event"]})')
        previous = parse_day(event['day']) or previous
    ids = {entry.get('id') for entry in entries if isinstance(entry, dict)}
    previous = None
    for run in runs:
        if not isinstance(run, dict) or set(run) != {'day', 'scan', 'ref', 'triggers'} or \
                run.get('scan') not in SCANS or not isinstance(run.get('ref'), str) or \
                not isinstance(run.get('triggers'), list):
            errors.append(f'{where}: a run has day, scan (light or full), ref (its report) and triggers')
            continue
        errors += date_errors(where, 'run day', run['day'])
        day = parse_day(run['day'])
        if day and day > context.today:
            errors.append(f'{where}: the run of {run["day"]} is after today')
        if previous and day and day < previous:
            errors.append(f'{where}: runs are recorded in day order ({run["day"]})')
        previous = day or previous
        errors += reference_errors(where, f'run {run["day"]} ref', run['ref'], context.root)
        unknown = [trigger for trigger in run['triggers'] if trigger not in ids]
        if unknown:
            errors.append(f'{where}: the run of {run["day"]} names unknown triggering entries {unknown}')
    if errors:
        return errors
    if not any(run['scan'] == 'full' for run in runs):
        return [f'{where}: review.runs records the full research the register was assembled from']
    latest = max(parse_day(run['day']) for run in runs)
    if not any(parse_day(event['day']) > latest for event in calendar):
        errors.append(f'{where}: the review calendar names no event after the latest run ({latest}); add the next '
                      'meetings and events from their published schedules')
    due, scan, reason = review_due(review)
    if parse_day(review['next']) != due:
        errors.append(f'{where}: review.next {review["next"]} is not the due day {due} ({scan} scan after {reason}); '
                      'scripts/register-review.py due prints it')
    elif due < context.today:
        errors.append(f'{where}: the scheduled {scan} review was due on {review["next"]} ({reason}); '
                      'run scripts/register-review.py')
    return errors


def rendered_differs(code, record, register, rules):
    """The register's rules no longer render to the reviewed bytes; a rule that cannot render is its entry's error."""
    try:
        return _rules.digest(_rules.render(code, record['generation'], register, rules)) != record['sha256']
    except (KeyError, TypeError, _rules.RuleError):
        return False


def rule_generation_errors(register, context):
    """Every jurisdiction with rules has a reviewed generation whose committed file is the one reviewed."""
    where = 'legal register: rule_generations'
    records = register.get('rule_generations')
    if not isinstance(records, dict):
        return [f'{where} maps each jurisdiction with rules to its reviewed generation']
    try:
        holding = _rules.rules_by_jurisdiction(register)
    except (KeyError, TypeError):
        return []  # the entry errors name the malformed entry
    errors = [f'{where}: {code} has rules but no reviewed generation; review them with python '
              f'{_rules.GENERATOR} --review {code}' for code in sorted(set(holding) - set(records))]
    errors += [f'{where}: {code} holds no rule, so it has no generation'
               for code in sorted(set(records) - set(holding))]
    for code in sorted(set(holding) & set(records)):
        record = records[code]
        keys = set(record) if isinstance(record, dict) else set()
        if keys != {'generation', 'reviewed', 'sha256'} or type(record['generation']) is not int or \
                record['generation'] < 1 or \
                not isinstance(record['sha256'], str) or not SHA256.match(record['sha256']):
            errors.append(f'{where}: {code} has a generation (from 1), its reviewed day and the sha256 of its file')
            continue
        errors += date_errors(f'{where}: {code}', 'reviewed', record['reviewed'])
        if parse_day(record['reviewed']) and parse_day(record['reviewed']) > context.today:
            errors.append(f'{where}: {code} was reviewed on {record["reviewed"]}, after today')
        path = context.root / _rules.file_name(code)
        if not path.is_file():
            errors.append(f'{where}: {code}\'s generation {_rules.file_name(code)} is missing; run python '
                          f'{_rules.GENERATOR}')
        elif hashlib.sha256(path.read_bytes()).hexdigest() != record['sha256']:
            errors.append(f'{where}: {_rules.file_name(code)} changed since generation {record["generation"]} was '
                          f'reviewed; review it with python {_rules.GENERATOR} --review {code}')
        elif rendered_differs(code, record, register, holding[code]):
            errors.append(f'{where}: {code}\'s rules changed since generation {record["generation"]} was reviewed; '
                          f'review them with python {_rules.GENERATOR} --review {code}')
    return errors


def screening_entries(register):
    """{id: entry} of the legal entries whose active check is the sanctions screening."""
    return {entry['id']: entry for entry in register.get('entries') or []
            if isinstance(entry, dict) and isinstance(entry.get('check'), dict) and
            entry['check'].get('ref') == SCREENING_CHECK and entry['check'].get('state') == 'active'}


def sanctions_read_errors(where, read, context):
    """The record of the official file read: null until it is read."""
    if read is None:
        return []
    if not isinstance(read, dict) or set(read) != SANCTIONS_READ_KEYS or type(read['bytes']) is not int or \
            read['bytes'] < 1 or type(read['parties']) is not int or read['parties'] < 0 or \
            not isinstance(read['sha256'], str) or not SHA256.match(read['sha256']) or \
            not isinstance(read['published'], str):
        return [f'{where}: read is null or holds the day, publication, bytes, sha256 and parties of the file read']
    errors = date_errors(where, 'read.day', read['day'])
    published = parse_day(read['published'][:10])
    read_day = parse_day(read['day'])
    if not PUBLISHED.match(read['published']) or published is None:
        errors.append(f'{where}: read.published is the publication day or UTC instant (YYYY-MM-DD[Thh:mm:ssZ])')
    elif read_day and published > read_day:
        errors.append(f'{where}: the file read on {read["day"]} was published after it, on {read["published"]}')
    if read_day and read_day > context.today:
        errors.append(f'{where}: read on {read["day"]}, after today')
    return errors


def sanctions_list_errors(register, context):
    """Each authority's official list names a screening entry, an https URL on an official host of the entry's
    jurisdiction, the hosts it may redirect to, an importer format, its maximum age and the file read; every
    screening entry has a list or a pending reason, never both."""
    where = 'legal register: sanctions_lists'
    section = register.get('sanctions_lists')
    if not isinstance(section, dict) or set(section) != {'about', 'lists', 'pending', 'embargoes'} or \
            not isinstance(section['lists'], dict) or not isinstance(section['pending'], dict):
        return [f"{where} holds about, lists (each authority's official file), pending (a reason per entry) and "
                "embargoes"]
    screening = screening_entries(register)
    errors, served = [], set()
    for authority, config in section['lists'].items():
        at = f'{where}: {authority}'
        if not ID.match(authority):
            errors.append(f'{at}: an authority is a dotted lower-case id')
        if not isinstance(config, dict) or set(config) != SANCTIONS_LIST_KEYS:
            errors.append(f'{at} has {", ".join(sorted(SANCTIONS_LIST_KEYS))}')
            continue
        entry = screening.get(config['entry'])
        if entry is None:
            errors.append(f'{at}: entry {config["entry"]!r} is no entry whose active check is the screening '
                          f'({SCREENING_CHECK})')
        else:
            served.add(config['entry'])
            code = entry['instrument']['jurisdiction'] if isinstance(entry.get('instrument'), dict) else None
            hosts = (register.get('jurisdictions') or {}).get(code, {}).get('hosts', [])
            host = host_of(config['url'])
            if host is None or not any(host == official or host.endswith('.' + official) for official in hosts):
                errors.append(f'{at}: {config["url"]} is not an https URL on an official {code} host '
                              f'({", ".join(hosts)})')
        if not isinstance(config['title'], str) or not config['title']:
            errors.append(f'{at}: title names the list')
        form = _sanctions.READERS.get(config['format'])
        if form is None:
            errors.append(f'{at}: format is one of {", ".join(sorted(_sanctions.READERS))} ({_sanctions.TOOL})')
        elif form.posts != (config['post'] is not None) or (form.posts and (
                not isinstance(config['post'], dict) or not config['post'] or
                not all(isinstance(key, str) and isinstance(value, str) for key, value in config['post'].items()))):
            errors.append(f'{at}: post is null for a file, the search posted (an object of texts) for an '
                          f"application's answer ({config['format']})")
        if not isinstance(config['delivery'], list) or \
                not all(isinstance(host, str) and HOST.match(host) for host in config['delivery']):
            errors.append(f'{at}: delivery lists the hosts its URL may redirect to (lower case)')
        if type(config['max_age_days']) is not int or not 1 <= config['max_age_days'] <= MAX_LIST_AGE_DAYS:
            errors.append(f"{at}: max_age_days is 1 to {MAX_LIST_AGE_DAYS} (the decoder's bound)")
        errors += sanctions_read_errors(at, config['read'], context)
    for entry_id, reason in section['pending'].items():
        if entry_id not in screening:
            errors.append(f'{where}: pending names {entry_id!r}, which is no screening entry')
        elif entry_id in served:
            errors.append(f'{where}: {entry_id} has a list, so it is not pending')
        if not isinstance(reason, str) or not reason:
            errors.append(f'{where}: pending {entry_id} gives its reason')
    for entry_id in sorted(set(screening) - served - set(section['pending'])):
        errors.append(f'{where}: the screening entry {entry_id} has no list and no pending reason')
    return errors + embargo_errors(register, section, screening, context.today)


def embargo_errors(register, section, screening, today):
    """The embargoed destinations authored per authority (scripts/import-sanctions.py's rules for each generation),
    each serving a screening entry and no authority of an official file; every screening entry has an embargo
    generation or a reason it has none (not yet read, or an instrument that embargoes no destination)."""
    where = 'legal register: sanctions_lists: embargoes'
    embargoes = section['embargoes']
    if not isinstance(embargoes, dict) or set(embargoes) != {'about', 'generations', 'reasons'} or \
            not isinstance(embargoes['generations'], dict) or not isinstance(embargoes['reasons'], dict):
        return [f'{where} holds about, generations (the destinations each authority embargoes) and reasons (why a '
                'screening entry has none)']
    errors, served = [], set()
    for authority, record in embargoes['generations'].items():
        errors += [f'{where}: {error}' for error in _sanctions.embargo_errors(authority, record, register,
                                                                               today.isoformat())]
        if authority in section['lists']:
            errors.append(f'{where}: {authority} is the authority of an official file')
        entry_id = record.get('entry') if isinstance(record, dict) else None
        if entry_id in screening:
            served.add(entry_id)
        elif isinstance(record, dict):
            errors.append(f'{where}: {authority}: entry {entry_id!r} is no entry whose active check is the screening '
                          f'({SCREENING_CHECK})')
    for entry_id, reason in embargoes['reasons'].items():
        if entry_id not in screening:
            errors.append(f'{where}: reasons names {entry_id!r}, which is no screening entry')
        elif entry_id in served:
            errors.append(f'{where}: {entry_id} has an embargo generation, so it needs no reason')
        if not isinstance(reason, str) or not reason:
            errors.append(f'{where}: reasons {entry_id} gives its reason')
    for entry_id in sorted(set(screening) - served - set(embargoes['reasons'])):
        errors.append(f'{where}: the screening entry {entry_id} has no embargo generation and no reason')
    return errors


def finding_errors(where, findings, entries, required):
    """A record's findings: one per export-control obligation it classifies against, each with its classification,
    authorization, whether a report is owed and its basis in plain words; a head record answers exactly `required`."""
    if not isinstance(findings, list) or not findings:
        return [f'{where}: findings classify the export against each obligation']
    errors, named = [], []
    for finding in findings:
        if not isinstance(finding, dict) or set(finding) != {'entry', 'classification', 'authorization', 'report',
                                                             'basis'} or \
                not all(isinstance(finding.get(key), str) and finding[key] for key in
                        ('entry', 'classification', 'authorization', 'basis')) or \
                not isinstance(finding.get('report'), bool):
            errors.append(f'{where}: a finding has entry, classification, authorization, report (true when a report '
                          'is owed) and basis')
            continue
        entry = entries.get(finding['entry'])
        if entry is None or entry.get('topic') != 'export-control':
            errors.append(f'{where}: finding {finding["entry"]} is no export-control entry of the register')
        if finding['entry'] in named:
            errors.append(f'{where}: finding {finding["entry"]} is stated twice')
        named.append(finding['entry'])
    if required is not None and not errors and set(named) != required:
        errors.append(f'{where}: the findings answer {", ".join(sorted(set(named)))}, not the obligations whose '
                      f'active check is the classification ({", ".join(sorted(required))})')
    return errors


def classification_record_errors(where, record, entries, required, context):
    if not isinstance(record, dict) or set(record) != {'release', 'inventory', 'reviewed', 'findings', 'counsel'}:
        return [f'{where}: a record has release, inventory, reviewed, findings and counsel']
    errors = []
    if not isinstance(record['inventory'], str) or not SHA256.match(record['inventory']):
        errors.append(f'{where}: inventory is the sha256 of the export\'s inventory it was reviewed against')
    errors += date_errors(where, 'reviewed', record['reviewed'])
    reviewed = parse_day(record['reviewed'])
    if reviewed and reviewed > context.today:
        errors.append(f'{where}: reviewed {record["reviewed"]} is after today')
    errors += finding_errors(where, record['findings'], entries, required)
    counsel = record['counsel']
    if not isinstance(counsel, dict) or set(counsel) != {'needed', 'reviewed'} or \
            not isinstance(counsel.get('needed'), bool):
        return errors + [f'{where}: counsel has needed and reviewed (its day)']
    errors += date_errors(where, 'counsel.reviewed', counsel['reviewed'], required=False)
    answered = parse_day(counsel['reviewed'])
    if counsel['reviewed'] and not counsel['needed']:
        errors.append(f'{where}: counsel.reviewed records the review a needed flag asked for')
    elif answered and (answered > context.today or (reviewed and answered < reviewed)):
        errors.append(f'{where}: counsel.reviewed {counsel["reviewed"]} is not between the record\'s review and '
                      'today')
    findings = record['findings'] if isinstance(record['findings'], list) else []
    asking = sorted(finding['entry'] for finding in findings if isinstance(finding, dict) and
                    isinstance(entries.get(finding.get('entry')), dict) and
                    isinstance(entries[finding['entry']].get('counsel'), dict) and
                    entries[finding['entry']]['counsel'].get('needed') is True)
    if asking and not counsel['needed']:
        errors.append(f'{where}: {", ".join(asking)} need counsel, so the classification does')
    if record['release'] is not None and counsel['needed'] and not counsel['reviewed']:
        errors.append(f'{where}: released before counsel reviewed its classification (a user action)')
    return errors


def classification_errors(register, context):
    """Every export's cryptography inventory, recomputed from the tree, is the one its head classification record
    was reviewed against; released records are frozen history (docs/design/registers.md#crypto-classification)."""
    where = 'legal register: crypto_classifications'
    classifications = register.get('crypto_classifications', {})
    if not isinstance(classifications, dict):
        return [f'{where} maps each export to its classification records']
    try:
        inventory = _inventory.build(context.root)
    except _inventory.InventoryError as error:
        return [f'{where}: {error}']
    entries = {entry.get('id'): entry for entry in register.get('entries') or [] if isinstance(entry, dict)}
    required = {entry_id for entry_id, entry in entries.items() if entry.get('state') in PINNED and
                isinstance(entry.get('check'), dict) and entry['check'].get('state') == 'active' and
                entry['check'].get('ref') == _inventory.GENERATOR}
    live = {export['id']: export for export in inventory['exports']}
    errors = []
    for export_id in sorted(set(live) | set(classifications)):
        records = classifications.get(export_id)
        if records is None:
            errors.append(f'{where}: the export {export_id} has no classification; author its head record with its '
                          f'findings and review it with python {_inventory.GENERATOR} --review {export_id}')
            continue
        if not isinstance(records, list) or not records:
            errors.append(f'{where}: {export_id} holds a list of classification records')
            continue
        releases = [record.get('release') for record in records if isinstance(record, dict)]
        heads = [index for index, release in enumerate(releases) if release is None]
        if export_id in live and heads != [len(records) - 1]:
            errors.append(f'{where}: {export_id} ends with exactly one head record (release null)')
        elif export_id not in live and heads:
            errors.append(f'{where}: {export_id} is no longer an export; delete its head record (its released '
                          'records stay)')
        released = [release for release in releases if release is not None]
        if any(not isinstance(release, str) or not _inventory.RELEASE.match(release) for release in released) or \
                len(set(released)) != len(released):
            errors.append(f'{where}: {export_id}\'s releases are distinct MAJOR.MINOR.PATCH[-PRE] versions')
        for record in records:
            release = record.get('release') if isinstance(record, dict) else None
            head = release is None and export_id in live
            errors += classification_record_errors(f'{where}: {export_id} {release or "head"}', record, entries,
                                                   required if head else None, context)
        if export_id in live and heads == [len(records) - 1] and \
                records[-1].get('inventory') != _inventory.digest(live[export_id]):
            errors.append(f'{where}: {export_id}\'s cryptography inventory changed since its classification was '
                          f'reviewed on {records[-1].get("reviewed")}; restate its findings and review them with '
                          f'python {_inventory.GENERATOR} --review {export_id}')
    return errors


def counsel_states(register):
    """{(target, id): counsel} of everything that can need counsel: each entry, and each export's head classification
    record (released records are frozen history). Malformed items are left to the entry and classification errors."""
    states = {('entry', entry.get('id')): entry.get('counsel') for entry in register.get('entries') or []
              if isinstance(entry, dict)}
    classifications = register.get('crypto_classifications')
    for export_id, records in (classifications.items() if isinstance(classifications, dict) else []):
        if isinstance(records, list) and records and isinstance(records[-1], dict) and \
                records[-1].get('release') is None:
            states[('classification', export_id)] = records[-1].get('counsel')
    return {item: counsel for item, counsel in states.items() if isinstance(counsel, dict)}


def outstanding(counsel):
    return counsel.get('needed') is True and counsel.get('reviewed') is None


def counsel_question_errors(where, questions, states):
    """([(target, id)] asked, errors) of one review's questions: each names one entry or one export's head
    classification, once, with the exact question for counsel."""
    if not isinstance(questions, list) or not questions:
        return [], [f'{where}: questions lists what counsel is asked, one item each']
    asked, errors = [], []
    for question in questions:
        targets = [target for target in COUNSEL_TARGETS if isinstance(question, dict) and target in question]
        if len(targets) != 1 or set(question) != {targets[0], 'question'} or \
                not isinstance(question['question'], str) or not question['question'].strip().endswith('?'):
            errors.append(f'{where}: a question names one entry or classification and asks its question (ending '
                          'with "?")')
            continue
        item = (targets[0], question[targets[0]])
        if item not in states:
            errors.append(f'{where}: asks about the {item[0]} {item[1]}, which the register does not hold')
        elif item in asked:
            errors.append(f'{where}: asks about the {item[0]} {item[1]} twice')
        asked.append(item)
    return asked, errors


def counsel_review_errors(register, context):
    """Counsel never blocks implementation or a row (user decision 2026-11-01): every outstanding counsel item is asked
    about in exactly one open review with its exact question, an open review asks only about outstanding items, and
    every counsel answer an item records is the answer day of a review that asked about it
    (docs/design/registers.md#counsel-reviews)."""
    where = 'legal register: counsel_reviews'
    reviews = register.get('counsel_reviews')
    if not isinstance(reviews, list):
        return [f'{where} lists the dated, named counsel reviews and their questions']
    states = counsel_states(register)
    errors, seen, open_items, answered = [], set(), {}, collections.defaultdict(set)
    for review in reviews:
        if not isinstance(review, dict) or set(review) != COUNSEL_REVIEW_KEYS or \
                not isinstance(review['id'], str) or not ID.match(review['id']) or \
                not isinstance(review['title'], str) or not review['title']:
            errors.append(f'{where}: a review has an id, a title, the day it was opened, the day counsel answered '
                          '(null while open) and its questions')
            continue
        name = f'{where}: {review["id"]}'
        if review['id'] in seen:
            errors.append(f'{name} is named twice')
        seen.add(review['id'])
        errors += date_errors(name, 'opened', review['opened'])
        errors += date_errors(name, 'answered', review['answered'], required=False)
        opened, answer = parse_day(review['opened']), parse_day(review['answered'])
        if opened and (opened > context.today or (answer and not opened <= answer <= context.today)):
            errors.append(f'{name}: opened {review["opened"]} and answered {review["answered"]} are not in order '
                          'up to today')
        asked, question_errors = counsel_question_errors(name, review['questions'], states)
        errors += question_errors
        for item in asked:
            if item not in states:
                continue
            if review['answered'] is not None:
                answered[item].add(review['answered'])
            elif item in open_items:
                errors.append(f'{name}: the {item[0]} {item[1]} is already asked about in the open review '
                              f'{open_items[item]}')
            elif not outstanding(states[item]):
                errors.append(f'{name}: asks about the {item[0]} {item[1]}, whose counsel is not outstanding; drop '
                              'the question or record the answer')
            else:
                open_items[item] = review['id']
    for item, counsel in sorted(states.items()):
        if outstanding(counsel) and item not in open_items:
            errors.append(f'{where}: the {item[0]} {item[1]} needs counsel, but no open review asks about it; add '
                          'its exact question to an open review')
        elif isinstance(counsel.get('reviewed'), str) and counsel['reviewed'] not in answered[item]:
            errors.append(f'{where}: the {item[0]} {item[1]} records counsel\'s answer of {counsel["reviewed"]}, '
                          'but no review answered that day asked about it')
    return errors


def register_errors(domain, register, context):
    where = f'{domain} register'
    if not isinstance(register, dict) or register.get('schema') != SCHEMA or register.get('domain') != domain:
        return [f'{where}: schema must be {SCHEMA!r} and domain {domain!r}']
    errors = []
    unknown = set(register) - REGISTER_KEYS - DOMAINS[domain]['register_keys']
    if unknown:
        errors.append(f'{where}: unknown keys {sorted(unknown)}')
    snapshot = register.get('snapshot')
    if not isinstance(snapshot, dict) or set(snapshot) != {'date', 'method'}:
        errors.append(f'{where}: snapshot has date and method')
    else:
        errors += date_errors(where, 'snapshot.date', snapshot['date'])
        if parse_day(snapshot['date']) and parse_day(snapshot['date']) > context.today:
            errors.append(f'{where}: snapshot.date {snapshot["date"]} is after today')
    entries = register.get('entries')
    errors += review_errors(where, domain, register.get('review'), entries if isinstance(entries, list) else [],
                            context)
    if not isinstance(entries, list) or not entries:
        return errors + [f'{where}: entries is a non-empty list']
    seen = set()
    for entry in entries:
        if not isinstance(entry, dict):
            errors.append(f'{where}: every entry is an object')
            continue
        if entry.get('id') in seen:
            errors.append(f'{where}: duplicate entry {entry.get("id")}')
        seen.add(entry.get('id'))
        errors += entry_errors(entry, domain, register, context)
    named = {row.lower() for entry in entries if isinstance(entry, dict) for row in entry.get('rows') or []
             if isinstance(row, str)}
    for row in register.get('governed_rows', []):
        if context.row_state(row) is None:
            errors.append(f'{where}: governed row {row!r} is not a ROADMAP row')
        elif row.lower() not in named:
            errors.append(f'{where}: governed row {row} names no register entry')
    if domain == 'standards':
        errors += checklist_errors(register, context)
    elif domain == 'legal':
        errors += jurisdiction_errors(register) + scope_errors(register, context) + topic_errors(entries) + \
            rule_generation_errors(register, context) + classification_errors(register, context) + \
            counsel_review_errors(register, context) + sanctions_list_errors(register, context)
    return errors


def next_expiry(register, today):
    """(day, entry id) of the pinned draft that expires first, for the summary line."""
    upcoming = []
    for entry in register.get('entries', []):
        spec = entry.get('spec', {})
        if entry.get('state') in PINNED and spec.get('type') == 'draft' and spec.get('status') not in HELD_DRAFT:
            day = draft_expiry(spec.get('posted'))
            if day and day > today:
                upcoming.append((day, entry['id']))
    return min(upcoming, default=None)


def legal_summary(register, today):
    """The summary tail of the legal register: the binding obligations and the next one to take effect."""
    entries = [entry for entry in register['entries'] if entry['state'] in PINNED]
    binding = sum(bool(live_scopes(entry, register)) and in_force(entry, today) for entry in entries)
    upcoming = min(((parse_day(entry['effective']), entry['id']) for entry in entries
                    if parse_day(entry['effective']) and parse_day(entry['effective']) > today), default=None)
    live = sum(scope['state'] == 'live' for scope in register['scopes'])
    reviews = [review for review in register['counsel_reviews'] if review['answered'] is None]
    asked = sum(len(review['questions']) for review in reviews)
    tail = f'; {binding} binding on {live} live scopes; open counsel questions: {asked} in {len(reviews)} ' + \
        ('review' if len(reviews) == 1 else 'reviews')
    return tail + (f'; the next to take effect is {upcoming[1]} on {upcoming[0]}' if upcoming else '')


def check(root, today):
    """[(domain, register or None, errors)] for every register of the tree."""
    context = Context(root, today)
    results = []
    for domain, relative in REGISTERS.items():
        path = root / relative
        try:
            register = json.loads(path.read_text(encoding='utf-8'))
        except (OSError, ValueError) as error:
            results.append((domain, None, [f'{relative}: {error}']))
            continue
        results.append((domain, register, register_errors(domain, register, context)))
    return results


def main(argv=None):
    if hasattr(sys.stdout, 'reconfigure'):
        sys.stdout.reconfigure(encoding='utf-8')
    parser = argparse.ArgumentParser(description='Standards and obligations register guard')
    parser.add_argument('--root', default=str(ROOT), help='repository root (tests use a fixture)')
    parser.add_argument('--today', help='judge as of this YYYY-MM-DD day instead of the UTC date')
    args = parser.parse_args(argv)
    today = parse_day(args.today) if args.today else datetime.datetime.now(datetime.timezone.utc).date()
    if today is None:
        parser.error(f'--today must be YYYY-MM-DD, not {args.today!r}')
    failed = False
    for domain, register, errors in check(Path(args.root).resolve(), today):
        for error in errors:
            print('FAIL: ' + error)
        failed = failed or bool(errors)
        if register is not None and not errors:
            entries = register['entries']
            pinned = sum(entry['state'] in PINNED for entry in entries)
            if domain == 'legal':
                tail = legal_summary(register, today)
            else:
                soonest = next_expiry(register, today)
                tail = f'; the first pinned draft to expire is {soonest[1]} on {soonest[0]}' if soonest else ''
            print(f'PASS: {domain} register: {len(entries)} entries, {pinned} pinned, next review '
                  f'{register["review"]["next"]}{tail}')
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
