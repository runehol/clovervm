import zlib

# Exercise both native growth paths and large VM bytes mappings.
payload = bytes(16 * 1024 * 1024 + 1)
stored = zlib.compress(payload, level=0)
assert len(stored) > len(payload)
assert zlib.decompress(stored) == payload
packed = zlib.compress(payload)
assert zlib.decompress(packed, bufsize=1) == payload
