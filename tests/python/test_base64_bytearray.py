# Independently written regressions checked against CPython 3.14.10.
import base64
import binascii


# Cover each remainder for the core encoders and a mutable snapshot in each
# alias. Include NUL and high bytes in inputs that span more than one block.
base32_inputs = (b'', b'f', b'fo', b'foo', b'foob', b'fooba', b'\x00\x7f\x80\xffxy')
cases = (
    (base64.b16encode, base64.b16decode, (b'', b'f', b'\x00\x7f\x80\xff')),
    (base64.b32encode, base64.b32decode, base32_inputs),
    (base64.b32hexencode, base64.b32hexdecode, base32_inputs),
    (base64.b64encode, base64.b64decode, (b'', b'f', b'fo', b'foo', b'\x00\x80\xffx')),
    (base64.standard_b64encode, base64.standard_b64decode, (b'', b'fo')),
    (base64.urlsafe_b64encode, base64.urlsafe_b64decode, (b'', b'\xfb\xff')),
)
for case in cases:
    encode = case[0]
    decode = case[1]
    for raw in case[2]:
        expected = encode(raw)
        data = bytearray(raw)
        encoded = encode(data)
        assert encoded.__class__ is bytes
        assert encoded == expected and bytes(data) == raw
        encoded_data = bytearray(encoded)
        decoded = decode(encoded_data)
        assert decoded.__class__ is bytes
        assert decoded == raw and bytes(encoded_data) == expected
        data.clear()
        encoded_data.clear()
        assert decoded == raw and encoded == expected


# Pin collisions and non-ASCII translation explicitly with independent outputs.
for case in ((b'-_', b'-_8=', b'\xfb\xff', True),
             (b'/+', b'/+8=', b'\xfb\xff', False),
             (b'++', b'++8=', b'\xff\xff', False),
             (b'==', b'==8=', b'\xff\xff?', True),
             (b'\x00\xff', b'\x00\xff8=', b'\xfb\xff', True)):
    option = bytearray(case[0])
    assert base64.b64encode(bytearray(b'\xfb\xff'), option) == case[1]
    assert base64.b64decode(bytearray(case[1]), option, case[3]) == case[2]
    assert bytes(option) == case[0]

assert base64.b64decode(bytearray(b'-_8='), '-_') == b'\xfb\xff'
assert base64.b64decode('-_8=', bytearray(b'-_')) == b'\xfb\xff'
assert base64.b16decode(bytearray(b'666f6f'), True) == b'foo'
assert base64.b32decode(bytearray(b'mzxw6==='), True) == b'foo'
assert base64.b32hexdecode(bytearray(b'cpnmu==='), True) == b'foo'
assert base64.b32decode('01======', map01=bytearray(b'L')) == b'r'
assert base64.b32decode(bytearray(b'01======'), map01='L') == b'r'
for case in ((b'I', b'M1O23456', b'b\x1d\xad\xf3\xbe'),
             (b'L', b'01======', b'r'),
             (b'X', b'01======', b'u'),
             (b'\x00', b'01======', None),
             (b'\xff', b'01======', None)):
    try:
        result = base64.b32decode(bytearray(case[1]), map01=bytearray(case[0]))
    except binascii.Error:
        assert case[2] is None
    else:
        assert result == case[2]
assert base64.b32decode(bytearray(), map01=bytearray(b'I')) == b''


def raises(call, args, kind):
    caught = False
    try:
        call(*args)
    except kind:
        caught = True
    assert caught


for alt in (bytearray(), bytearray(b'x'), bytearray(b'xyz')):
    raises(base64.b64encode, (bytearray(), alt), AssertionError)
    raises(base64.b64decode, (bytearray(), alt), AssertionError)
for mapping in (bytearray(), bytearray(b'xx')):
    raises(base64.b32decode, (bytearray(), False, mapping), AssertionError)
# Invalid data wins over invalid options at each wrapper's specified stage.
raises(base64.b64encode, (None, bytearray(b'x')), TypeError)
raises(base64.b64decode, (chr(233), bytearray(b'x')), ValueError)
raises(base64.b32decode, (bytearray(b'x'), False, []), binascii.Error)
raises(base64.b64encode, (bytearray(), '-_'), TypeError)
raises(base64.b64decode, (bytearray(), chr(233)), ValueError)
for case in cases:
    encode = case[0]
    decode = case[1]
    for invalid in (None, 42, [], [65, 65], (65, 65)):
        raises(encode, (invalid,), TypeError)
        raises(decode, (invalid,), TypeError)
for case in ((base64.b16decode, b'0'),
             (base64.b16decode, b'gg'),
             (base64.b32decode, b'MY====='),
             (base64.b32decode, b'!Y======'),
             (base64.b32hexdecode, b'CO====='),
             (base64.b64decode, b'Zg=')):
    raises(case[0], (bytearray(case[1]),), binascii.Error)
raises(base64.b64decode, (bytearray(b'Z!g=='), None, True), binascii.Error)
assert base64.b64decode(bytearray(b'Z!g==')) == b'f'
# Data and an option may be the same mutable object.
shared = bytearray(b'-_')
assert base64.b64encode(shared, shared) == b'LV8='
raises(base64.b64decode, (shared, shared), binascii.Error)
