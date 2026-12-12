import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import ibi  # noqa: E402

NAMES = ibi.BLOCK_NAMES


def member_str(text):
    raw = text.encode("latin-1") + b"\0"
    return struct.pack("<ii", 7, len(raw)) + raw


def member_float(value):
    return struct.pack("<ii", 6, 4) + struct.pack("<f", value)


def member(type_id, raw):
    return struct.pack("<ii", type_id, len(raw)) + raw


GET, RANDOM, TAG, ORIGIN = 36, 37, 49, 54           # interpreter.h: ID_GET, ID_RANDOM, ID_TAG, TYPE_ORIGIN
VECTOR, GREATER, LESS, EQUALS, NOT = 14, 15, 16, 17, 18     # interpreter.h: TK_VECTOR, TK_GREATER_THAN .. TK_NOT


def get_float(name):
    """get( FLOAT, "name" ) as the compiler writes it: the get marker, the type (TK_FLOAT), the name (3 members)"""
    return member(GET, struct.pack("<f", GET)), member_float(6), member(4, name.encode() + b"\0")


def op(type_id):
    return member(type_id, struct.pack("<f", 0))


def tag(name):
    """tag( "name", ORIGIN ): 3 members"""
    return member(TAG, struct.pack("<f", TAG)), member(4, name.encode() + b"\0"), member_float(ORIGIN)


def vector(x, y, z):
    """< x y z > as the compiler writes it: a TK_VECTOR marker, then three floats (4 members)"""
    return member(VECTOR, struct.pack("<f", VECTOR)), member_float(x), member_float(y), member_float(z)


def if_block(lhs, operator, rhs):
    lhs = lhs if isinstance(lhs, tuple) else (lhs,)
    rhs = rhs if isinstance(rhs, tuple) else (rhs,)
    return block("if", *lhs, op(operator), *rhs)


def block(name, *members, flags=0):
    return struct.pack("<iiB", 19 + NAMES.index(name), len(members), flags) + b"".join(members)


def script(*blocks):
    return b"IBI\0" + struct.pack("<f", 1.57) + b"".join(blocks)


class DecodeTest(unittest.TestCase):
    def test_commands_in_order(self):
        data = script(
            block("affect", member_str("kyle"), member_float(0)),
            block("use", member_str("door1")),
            block("set", member_str("SET_OBJECTIVE_SUCCEEDED"), member_str("OBJ3")),
            block("run", member_str("other/script")),
            block("block_end"),
        )
        blocks = ibi.decode(data)
        self.assertEqual([b["cmd"] for b in blocks], ["affect", "use", "set", "run", "block_end"])
        self.assertEqual(blocks[1]["args"], ["door1"])
        self.assertEqual(blocks[2]["args"], ["SET_OBJECTIVE_SUCCEEDED", "OBJ3"])
        self.assertEqual(blocks[0]["args"][0], "kyle")
        self.assertEqual(blocks[1]["depth"], 1)
        self.assertEqual(blocks[4]["depth"], 0)

    def test_summary_lists_what_matters(self):
        data = script(
            block("affect", member_str("kyle"), member_float(0)),
            block("use", member_str("door1")),
            block("kill", member_str("guard")),
            block("remove", member_str("crate")),
            block("set", member_str("SET_OBJECTIVE_SUCCEEDED"), member_str("OBJ3")),
            block("run", member_str("other/script")),
            block("signal", member_str("go")),
            block("waitsignal", member_str("ready")),
            block("camera", member_float(1)),
            block("sound", member_str("CHAN_VOICE"), member_str("x.mp3")),
        )
        s = ibi.summary(ibi.decode(data))
        self.assertEqual(s["uses"], ["door1"])
        self.assertEqual(s["kills"], ["guard"])
        self.assertEqual(s["removes"], ["crate"])
        self.assertEqual(s["sets"], [["SET_OBJECTIVE_SUCCEEDED", "OBJ3"]])
        self.assertEqual(s["runs"], ["other/script"])
        self.assertEqual(s["affects"], ["kyle"])
        self.assertEqual(s["signals"], ["go"])
        self.assertEqual(s["waitsignals"], ["ready"])
        self.assertTrue(s["camera"])
        self.assertEqual(s["other"], 1)          # the sound: never mistaken for harmless

    def test_unknown_block_counts_as_other(self):
        data = script(struct.pack("<iiB", 99, 0, 0))
        blocks = ibi.decode(data)
        self.assertEqual(blocks[0]["cmd"], "99")
        self.assertEqual(ibi.summary(blocks)["other"], 1)

    def test_sets_tied_to_their_affect_and_attached_scripts(self):
        data = script(
            block("set", member_str("SET_OBJECTIVE_SUCCEEDED"), member_str("OBJ1")),
            block("affect", member_str("crystals"), member_float(0)),
            block("set", member_str("SET_USESCRIPT"), member_str("kejim_base/crystals_up")),
            block("use", member_str("door2")),
            block("block_end"),
            block("kill", member_str("guard")),
            block("set", member_str("SET_DEATHSCRIPT"), member_str("NULL")),
        )
        s = ibi.summary(ibi.decode(data))
        self.assertEqual(s["acts"][:4], [[None, "set", "SET_OBJECTIVE_SUCCEEDED", "OBJ1", []],
                                     ["crystals", "set", "SET_USESCRIPT", "kejim_base/crystals_up", []],
                                     ["crystals", "use", "door2", None, []], [None, "kill", "guard", None, []]])
        self.assertEqual(s["attaches"], ["kejim_base/crystals_up"])

    def test_acts_carry_the_if_around_them(self):
        # if ( $get( FLOAT, "correct_combo" ) = 3 ) { use exit_door } else { use alarm }; use after
        data = script(
            block("set", member_str("correct_combo"), member_str("+1")),
            if_block(get_float("correct_combo"), EQUALS, member_float(3)),
            block("use", member_str("exit_door")),
            if_block(member_float(1), LESS, get_float("dish_angle")),      # the get on the right: turned around
            block("remove", member_str("crate")),
            block("block_end"),
            block("block_end"),
            block("else"),
            block("use", member_str("alarm")),
            block("block_end"),
            block("use", member_str("after")),
        )
        acts = ibi.summary(ibi.decode(data))["acts"]
        three = {"var": "correct_combo", "op": "==", "value": 3.0}
        self.assertEqual(acts[0], [None, "set", "correct_combo", "+1", []])
        self.assertEqual(acts[1], [None, "use", "exit_door", None, [three]])
        self.assertEqual(acts[2], [None, "remove", "crate", None, [three, {"var": "dish_angle", "op": ">", "value": 1.0}]])
        self.assertEqual(acts[3], [None, "use", "alarm", None, [{"var": "correct_combo", "op": "!=", "value": 3.0}]])
        self.assertEqual(acts[4], [None, "use", "after", None, []])

    def test_reads_and_declares(self):
        data = script(
            block("declare", member_float(6), member_str("green_codeset1")),
            block("set", member_str("green_codeset1"), member_str("+1")),
            if_block(get_float("green_codeset1"), GREATER, member_float(3)),
            block("set", member_str("green_codeset1"), member_str("0")),
            block("block_end"),
        )
        s = ibi.summary(ibi.decode(data))
        self.assertEqual(s["declares"], ["green_codeset1"])
        self.assertEqual(s["reads"], [{"var": "green_codeset1", "op": ">", "value": 3.0}])
        self.assertEqual(s["acts"][1], [None, "set", "green_codeset1", "0", [{"var": "green_codeset1", "op": ">", "value": 3.0}]])

    def test_condition_not_on_a_variable_is_kept_as_is(self):
        data = script(
            if_block((member(RANDOM, struct.pack("<f", RANDOM)), member_float(0), member_float(1)), GREATER, member_float(0.5)),
            block("use", member_str("maybe")),
            block("block_end"),
        )
        when = ibi.summary(ibi.decode(data))["acts"][0][4]
        self.assertEqual(when, [{"expr": ["random(0, 1)", ">", "0.5"]}])

    def test_moves_and_rotations_are_acts_of_their_affect_target(self):
        data = script(
            block("affect", member_str("con_el"), member_float(0)),
            block("move", *tag("conr2"), member_float(1000)),
            block("move", *vector(10, 20, -30), member_float(500)),
            block("rotate", *vector(0, 90, 0), member_float(4000)),
            block("block_end"),
        )
        acts = ibi.summary(ibi.decode(data))["acts"]
        self.assertEqual(acts[0], ["con_el", "move", "tag:conr2", 1000.0, []])
        self.assertEqual(acts[1], ["con_el", "move", [10.0, 20.0, -30.0], 500.0, []])
        self.assertEqual(acts[2], ["con_el", "rotate", [0.0, 90.0, 0.0], 4000.0, []])

    def test_truncated_raises_value_error(self):
        data = script(block("use", member_str("door1")))
        with self.assertRaises(ValueError):
            ibi.decode(data[:-3])

    def test_bad_header_raises(self):
        with self.assertRaises(ValueError):
            ibi.decode(b"XXXX\0\0\0\0")


if __name__ == "__main__":
    unittest.main()
