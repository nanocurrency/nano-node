import pytest

from nano_mcp import units

GENESIS_KEY = bytes.fromhex("E89208DD038FBB269987689621D52292AE9C35941A7484756ECCED92A65093BA")
GENESIS_ACCOUNT = "nano_3t6k35gi95xu6tergt6p69ck76ogmitsa8mnijtpxm9fkcm736xtoncuohr3"


def test_encode_genesis():
    assert units.encode_account(GENESIS_KEY) == GENESIS_ACCOUNT


def test_decode_genesis_both_prefixes():
    assert units.decode_account(GENESIS_ACCOUNT) == GENESIS_KEY
    assert units.decode_account("xrb_" + GENESIS_ACCOUNT[5:]) == GENESIS_KEY
    assert units.check_account("xrb_" + GENESIS_ACCOUNT[5:]) == GENESIS_ACCOUNT


@pytest.mark.parametrize(
    "address",
    [
        GENESIS_ACCOUNT[:-1] + "4",  # checksum mismatch
        GENESIS_ACCOUNT[:10] + "4" + GENESIS_ACCOUNT[11:],  # body changed
        GENESIS_ACCOUNT[:-1],  # too short
        "nano_2" + GENESIS_ACCOUNT[6:],  # first character must be 1 or 3
        "nano_" + "0" * 60,  # character outside alphabet
        "ban_" + GENESIS_ACCOUNT[5:],
    ],
)
def test_decode_rejects(address):
    with pytest.raises(ValueError):
        units.decode_account(address)


def test_raw_to_xno():
    assert units.raw_to_xno("0") == "0"
    assert units.raw_to_xno(10**30) == "1"
    assert units.raw_to_xno("1") == "0.000000000000000000000000000001"
    assert units.raw_to_xno("1500000000000000000000000000000") == "1.5"
    assert units.raw_to_xno(str(2**128 - 1)) == "340282366.920938463463374607431768211455"


def test_xno_to_raw():
    assert units.xno_to_raw("1") == str(10**30)
    assert units.xno_to_raw("0.000000000000000000000000000001") == "1"
    assert units.xno_to_raw("340282366.920938463463374607431768211455") == str(2**128 - 1)


@pytest.mark.parametrize("value", ["0.0000000000000000000000000000001", "-1", "340282367", "abc"])
def test_xno_to_raw_rejects(value):
    with pytest.raises(ValueError):
        units.xno_to_raw(value)


def test_check_hash():
    assert units.check_hash("ab" * 32) == "AB" * 32
    with pytest.raises(ValueError):
        units.check_hash("ab" * 31)


def test_annotate_amounts_nested():
    data = {"balance": "1000000000000000000000000000000", "history": [{"amount": "5" + "0" * 29, "hash": "1" * 64}], "count": "3"}
    result = units.annotate_amounts(data)
    assert result["balance_xno"] == "1"
    assert result["history"][0]["amount_xno"] == "0.5"
    assert "count_xno" not in result
    assert "hash_xno" not in result["history"][0]


def test_annotate_raw_to_nano_amount_is_already_xno():
    assert units.annotate_amounts({"amount": "1"}, "raw_to_nano") == {"amount": "1"}
    assert units.annotate_amounts({"amount": str(10**30)}, "nano_to_raw")["amount_xno"] == "1"


def test_annotate_blocks_info_receivable_is_a_flag():
    entry = {"amount": str(10**30), "balance": "0", "receivable": "1", "pending": "1"}
    result = units.annotate_amounts({"blocks": {"A" * 64: entry}}, "blocks_info")["blocks"]["A" * 64]
    assert result["amount_xno"] == "1"
    assert "receivable_xno" not in result and "pending_xno" not in result


def test_annotate_legacy_send_balance_is_hex():
    block = {"type": "send", "previous": "0" * 64, "destination": "nano_x", "balance": "00000000000000000000000000001000", "work": "0", "signature": "0"}
    assert units.annotate_amounts({"contents": block})["contents"]["balance_xno"] == units.raw_to_xno(4096)
    # account_history raw entries for legacy sends carry a decimal balance alongside "account"
    entry = {"type": "send", "account": "nano_x", "balance": "1000", "amount": "1"}
    assert units.annotate_amounts(entry, "account_history")["balance_xno"] == units.raw_to_xno(1000)


def test_annotate_scalar_tallies_and_supply():
    assert units.annotate_amounts({"available": str(10**30)}, "available_supply")["available_xno"] == "1"
    history = units.annotate_amounts({"confirmations": [{"tally": str(2 * 10**30), "final": str(10**30), "blocks": "1"}]}, "confirmation_history")
    assert history["confirmations"][0]["tally_xno"] == "2"
    assert history["confirmations"][0]["final_xno"] == "1"
    assert "blocks_xno" not in history["confirmations"][0]
    info = units.annotate_amounts({"total_tally": str(10**30), "final_tally": "0"}, "confirmation_info")
    assert info["total_tally_xno"] == "1" and info["final_tally_xno"] == "0"


def test_annotate_amount_maps():
    result = units.annotate_amounts({"delegators": {"nano_a": str(10**30), "nano_b": "0"}}, "delegators")
    assert result["delegators_xno"] == {"nano_a": "1", "nano_b": "0"}
    nested = units.annotate_amounts({"blocks": {"nano_a": {"A" * 64: str(10**30)}}}, "accounts_receivable")
    assert nested["blocks_xno"] == {"nano_a": {"A" * 64: "1"}}
    # Hash lists and source records are not maps of amounts; source records get amount_xno in place
    assert "blocks_xno" not in units.annotate_amounts({"blocks": ["A" * 64]}, "receivable")
    sourced = units.annotate_amounts({"blocks": {"A" * 64: {"amount": str(10**30), "source": "nano_a"}}}, "receivable")
    assert "blocks_xno" not in sourced
    assert sourced["blocks"]["A" * 64]["amount_xno"] == "1"
    # Same key name in an action without amount maps is left alone
    assert "representatives_xno" not in units.annotate_amounts({"representatives": {"nano_a": "1"}}, "representatives_online")
