"""Exact amount conversion and account address validation, done locally without the node."""

import hashlib
import re
from typing import Any

RAW_PER_XNO = 10**30
MAX_RAW = 2**128 - 1

# Keys whose string values are raw amounts in RPC responses
AMOUNT_KEYS = frozenset(
    {
        "amount",
        "available",
        "balance",
        "confirmed_balance",
        "confirmed_pending",
        "confirmed_receivable",
        "final",
        "final_tally",
        "online_stake_total",
        "online_weight_minimum",
        "pending",
        "peers_stake_total",
        "quorum_delta",
        "receivable",
        "tally",
        "total_tally",
        "trended_stake_total",
        "weight",
    }
)

# Amount keys that mean something else in a given action's response
NOT_AMOUNT_KEYS_BY_ACTION = {
    "blocks_info": frozenset({"pending", "receivable"}),  # "1" or "0" flag for whether the send is still receivable
    "raw_to_nano": frozenset({"amount"}),  # already in XNO
}

# Keys holding maps of account or hash to raw amount, possibly nested by account, per action
AMOUNT_MAP_KEYS_BY_ACTION = {
    "accounts_receivable": frozenset({"blocks"}),
    "confirmation_info": frozenset({"representatives", "representatives_final"}),
    "delegators": frozenset({"delegators"}),
    "receivable": frozenset({"blocks"}),
    "representatives": frozenset({"representatives"}),
}

_ALPHABET = "13456789abcdefghijkmnopqrstuwxyz"
_DECODE = {c: i for i, c in enumerate(_ALPHABET)}
_ACCOUNT_RE = re.compile(r"^(nano|xrb)[_-]([13][" + _ALPHABET + r"]{59})$")
_HASH_RE = re.compile(r"^[0-9A-Fa-f]{64}$")
_DEC_AMOUNT_RE = re.compile(r"[0-9]+")
_HEX_AMOUNT_RE = re.compile(r"[0-9A-Fa-f]{32}")
_XNO_RE = re.compile(r"^(?=\.?\d)(\d*)(?:\.(\d{0,30}))?$")


def raw_to_xno(raw: str | int) -> str:
    """Convert a raw amount to an exact decimal XNO string."""
    value = int(raw)
    if value < 0 or value > MAX_RAW:
        raise ValueError(f"raw amount out of range: {raw}")
    whole, frac = divmod(value, RAW_PER_XNO)
    if frac == 0:
        return str(whole)
    return f"{whole}.{frac:030d}".rstrip("0")


def xno_to_raw(xno: str) -> str:
    """Convert a decimal XNO string to an exact raw amount string."""
    # Parsed as text rather than Decimal, whose default 28 digit precision silently rounds raw amounts
    match = _XNO_RE.match(str(xno).strip())
    if not match:
        raise ValueError(f"not a non-negative decimal XNO amount with at most 30 decimal places: {xno}")
    whole, frac = match.group(1) or "0", match.group(2) or ""
    raw = int(whole) * RAW_PER_XNO + int(frac.ljust(30, "0"))
    if raw > MAX_RAW:
        raise ValueError(f"amount out of range: {xno}")
    return str(raw)


def _checksum(public_key: bytes) -> int:
    return int.from_bytes(hashlib.blake2b(public_key, digest_size=5).digest(), "little")


def decode_account(address: str) -> bytes:
    """Return the 32 byte public key for an account address, raising ValueError if invalid."""
    match = _ACCOUNT_RE.match(address.strip())
    if not match:
        raise ValueError("malformed account address (expected nano_ followed by 60 base32 characters)")
    number = 0
    for c in match.group(2):
        number = (number << 5) | _DECODE[c]
    public_key = (number >> 40).to_bytes(32, "big")
    if number & 0xFFFFFFFFFF != _checksum(public_key):
        raise ValueError("account address checksum mismatch")
    return public_key


def encode_account(public_key: bytes) -> str:
    if len(public_key) != 32:
        raise ValueError("public key must be 32 bytes")
    number = (int.from_bytes(public_key, "big") << 40) | _checksum(public_key)
    chars = []
    for _ in range(60):
        chars.append(_ALPHABET[number & 0x1F])
        number >>= 5
    return "nano_" + "".join(reversed(chars))


def check_account(address: str) -> str:
    """Validate an account address and return it in canonical nano_ form."""
    return encode_account(decode_account(address))


def check_hash(value: str) -> str:
    if not _HASH_RE.match(value.strip()):
        raise ValueError(f"expected a 64 character hex block hash, got: {value!r}")
    return value.strip().upper()


def annotate_amounts(data: Any, action: str | None = None) -> Any:
    """Add a sibling '<key>_xno' to every raw amount so callers never have to do big integer math.
    A map of raw amounts gets a sibling '<key>_xno' map with the same keys."""
    return _annotate(data, NOT_AMOUNT_KEYS_BY_ACTION.get(action, frozenset()), AMOUNT_MAP_KEYS_BY_ACTION.get(action, frozenset()))


def _annotate(data: Any, skip: frozenset[str], maps: frozenset[str]) -> Any:
    if isinstance(data, list):
        return [_annotate(item, skip, maps) for item in data]
    if not isinstance(data, dict):
        return data
    # Legacy send blocks serialise their balance as hex; unlike account_history entries they have no "account"
    hex_balance = data.get("type") == "send" and "account" not in data
    result = {}
    for key, value in data.items():
        result[key] = _annotate(value, skip, maps)
        if key in AMOUNT_KEYS and key not in skip:
            xno = _raw_string_to_xno(value, base=16 if hex_balance and key == "balance" else 10)
            if xno is not None:
                result[f"{key}_xno"] = xno
        elif key in maps:
            xno_map = _amount_map_to_xno(value)
            if xno_map:
                result[f"{key}_xno"] = xno_map
    return result


def _raw_string_to_xno(value: Any, base: int = 10) -> str | None:
    # Checked up front because int() also accepts signs, whitespace and underscores
    if not isinstance(value, str) or not (_HEX_AMOUNT_RE if base == 16 else _DEC_AMOUNT_RE).fullmatch(value):
        return None
    try:
        return raw_to_xno(int(value, base))
    except ValueError:
        return None


def _amount_map_to_xno(value: Any) -> Any:
    if isinstance(value, str):
        return _raw_string_to_xno(value)
    # A dict holding amount keys is a record annotated in place, not a map of amounts
    if isinstance(value, dict) and not AMOUNT_KEYS & value.keys():
        converted = {k: x for k, v in value.items() if (x := _amount_map_to_xno(v)) is not None}
        return converted or None
    return None
