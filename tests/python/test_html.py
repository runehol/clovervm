# Examples adapted from CPython v3.14.10, Lib/test/test_html.py.
# Copyright (c) Python Software Foundation. See stdlib/html/PSF-LICENSE.
import html

text = "'<b>\"&amp;\"</b>'"
assert html.__all__ == ['escape', 'unescape']
assert html.escape(s=text) == '&#x27;&lt;b&gt;&quot;&amp;amp;&quot;&lt;/b&gt;&#x27;'
assert html.escape(text, quote=False) == "'&lt;b&gt;\"&amp;amp;\"&lt;/b&gt;'"
assert html.escape('plain \x00\U0001f642') == 'plain \x00\U0001f642'

assert html.unescape(s='&notin; &notin &notit; &amp=') == '\u2209 \xacin \xacit; &='
assert html.unescape('&AMP &Amp &apos &apos; &unknown;') == "& &Amp &apos ' &unknown;"
assert html.unescape('&CounterClockwiseContourIntegral;') == '\u2233'
assert html.unescape('&NotEqualTilde;&Ascr;') == '\u2242\u0338\U0001d49c'
assert html.unescape('&Tab;&NewLine;&amp;lt;&amp;;') == '\t\n&lt;&;'
assert html.unescape('&amp\xe9&notreallyaverylongunknownname123456789;') == (
    '&\xe9\xacreallyaverylongunknownname123456789;'
)

assert html.unescape('&#65;&#x41 &#X1F642;') == 'AA \U0001f642'
assert html.unescape('&#0;|&#55296;|&#1114112;') == '\ufffd|\ufffd|\ufffd'
assert html.unescape('&#13;&#128;&#129;&#159;') == '\r\u20ac\x81\u0178'
assert html.unescape('&#1;&#11;&#14;&#127;&#64976;&#65535;&#1114111;') == ''
assert html.unescape('&#9;&#10;&#12;') == '\t\n\f'
assert html.unescape('&#X; &#-2; &#\uff11; &#12\uff13; &&') == '&#X; &#-2; &#\uff11; \f\uff13; &&'
assert html.unescape('\ud800&copy;\x00') == '\ud800\xa9\x00'

events = []


class CustomText(str):
    def replace(self, old, new):
        events.append(old)
        return self


class Quote:
    def __bool__(self):
        events.append('quote')
        assert html.unescape('&lt;') == '<'
        return True


s = CustomText(text)
assert html.escape(s, Quote()) is s
assert events == ['&', '<', '>', 'quote', '"', "'"]


class StoredText(str):
    def __getitem__(self, index):
        raise AssertionError()

    def __len__(self):
        raise AssertionError()

    def __str__(self):
        raise AssertionError()


class HideAmpersand(str):
    def __contains__(self, value):
        assert value == '&'
        return False


s = StoredText('plain')
assert html.unescape(s) is s
s = StoredText('&unknown;')
assert html.unescape(s).__class__ is str
assert html.unescape(StoredText('&lt;')) == '<'
s = HideAmpersand('&lt;')
assert html.unescape(s) is s
s = []
assert html.unescape(s) is s

for call in (
    lambda: html.escape(),
    lambda: html.escape('x', s='y'),
    lambda: html.escape('x', unsupported=True),
    lambda: html.escape(b'a'),
    lambda: html.unescape(),
    lambda: html.unescape('x', False),
    lambda: html.unescape(b'a'),
    lambda: html.unescape(['&']),
):
    try:
        call()
    except TypeError:
        pass
    else:
        raise AssertionError('expected TypeError')

try:
    html.escape(1)
except AttributeError:
    pass
else:
    raise AssertionError('expected AttributeError')
