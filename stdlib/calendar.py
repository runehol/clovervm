"""Proleptic Gregorian calendars with English plain-text and HTML formatting.

Weekday and month constants and results are plain integers.
"""

# Portions adapted from CPython's Lib/calendar.py at v3.14.5.
# Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.
# The calendar classes also draw on Lib/calendar.py at v3.14.10.

from itertools import chain as _chain, repeat as _repeat
from operator import index as _index
from sys import maxsize as _maxsize


MONDAY = 0
TUESDAY = 1
WEDNESDAY = 2
THURSDAY = 3
FRIDAY = 4
SATURDAY = 5
SUNDAY = 6

JANUARY = 1
FEBRUARY = 2
MARCH = 3
APRIL = 4
MAY = 5
JUNE = 6
JULY = 7
AUGUST = 8
SEPTEMBER = 9
OCTOBER = 10
NOVEMBER = 11
DECEMBER = 12

error = ValueError


class IllegalMonthError(ValueError, IndexError):
    def __init__(self, month):
        self.month = month

    def __str__(self):
        return "bad month number " + repr(self.month) + "; must be 1-12"


class IllegalWeekdayError(ValueError):
    def __init__(self, weekday):
        self.weekday = weekday

    def __str__(self):
        return ("bad weekday number " + repr(self.weekday)
                + "; must be 0 (Monday) to 6 (Sunday)")


__all__ = [
    "IllegalMonthError", "IllegalWeekdayError", "setfirstweekday",
    "firstweekday", "isleap", "leapdays", "weekday", "monthrange", "timegm",
    "monthcalendar", "month", "prmonth", "calendar", "prcal", "weekheader",
    "Calendar", "TextCalendar", "HTMLCalendar",
    "JANUARY", "FEBRUARY", "MARCH", "APRIL", "MAY",
    "JUNE", "JULY", "AUGUST", "SEPTEMBER", "OCTOBER", "NOVEMBER",
    "DECEMBER", "MONDAY", "TUESDAY", "WEDNESDAY", "THURSDAY", "FRIDAY",
    "SATURDAY", "SUNDAY",
]

_mdays = (0, 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31)
_day_name = ("Monday", "Tuesday", "Wednesday", "Thursday", "Friday",
             "Saturday", "Sunday")
_day_abbr = ("Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun")
_month_name = ("", "January", "February", "March", "April", "May", "June",
               "July", "August", "September", "October", "November", "December")


def isleap(year):
    """Return whether year is a leap year."""
    return year % 4 == 0 and (year % 100 != 0 or year % 400 == 0)


def leapdays(y1, y2):
    """Count leap years in [y1, y2), assuming y1 <= y2."""
    y1 -= 1
    y2 -= 1
    return (y2 // 4 - y1 // 4) - (y2 // 100 - y1 // 100) + (y2 // 400 - y1 // 400)


def _date_component(value):
    # datetime.date converts all three arguments to C int before range checks.
    value = _index(value)
    if value < -2147483648 or value > 2147483647:
        raise OverflowError("calendar date component does not fit a C int")
    return value


def _monthlen(year, month):
    return _mdays[month] + (month == FEBRUARY and isleap(year))


def _validate_year_month(year, month):
    if not 1 <= year <= 9999:
        raise ValueError("year must be in 1..9999, not " + str(year))
    if not 1 <= month <= 12:
        raise ValueError("month must be in 1..12, not " + str(month))


def _days_before_month(year, month):
    # 0001-01-01 was Monday. Count complete years and preceding months.
    previous = year - 1
    days = 365 * previous + previous // 4 - previous // 100 + previous // 400
    for preceding in range(1, month):
        days += _monthlen(year, preceding)
    return days


_EPOCH_DAYS = _days_before_month(1970, 1)


def weekday(year, month, day):
    """Return the weekday, Monday=0, for a valid Gregorian date."""
    # Match calendar's mapping before datetime's argument conversion. This
    # keeps arbitrarily large, zero, and negative years within a 400-year cycle.
    if not 1 <= year <= 9999:
        year = 2000 + year % 400
    year = _date_component(year)
    month = _date_component(month)
    day = _date_component(day)
    # Int subclasses can override the comparisons or remainder used above.
    # Validate their normalized, exact-int result after all conversions.
    _validate_year_month(year, month)
    ndays = _monthlen(year, month)
    if not 1 <= day <= ndays:
        raise ValueError("day " + str(day) + " must be in range 1.."
                         + str(ndays) + " for month " + str(month)
                         + " in year " + str(year))
    days = _days_before_month(year, month)
    return (days + day - 1) % 7


def _validate_month(month):
    if not 1 <= month <= 12:
        raise IllegalMonthError(month)


def monthrange(year, month):
    """Return (weekday of first day, number of days) for the month."""
    _validate_month(month)
    day1 = weekday(year, month, 1)
    return day1, _monthlen(year, month)


class _CalendarIterator:
    """Defer source acquisition and close the iterator on exhaustion or error."""

    def __init__(self, start, convert=None):
        self._start = start
        self._source = None
        self._convert = convert
        self._running = False

    def __iter__(self):
        return self

    def __next__(self):
        if self._running:
            raise ValueError("generator already executing")
        self._running = True
        try:
            if self._start is not None:
                try:
                    self._source = iter(self._start())
                except StopIteration:
                    raise RuntimeError("generator raised StopIteration")
                self._start = None
            if self._source is None:
                raise StopIteration
            item = next(self._source)
            if self._convert is None:
                return item
            try:
                return self._convert(item)
            except StopIteration:
                raise RuntimeError("generator raised StopIteration")
        except BaseException:
            self._start = None
            self._source = None
            self._convert = None
            raise
        finally:
            self._running = False


def _previous_month(year, month):
    if month == JANUARY:
        return year - 1, DECEMBER
    return year, month - 1


def _next_month(year, month):
    if month == DECEMBER:
        return year + 1, JANUARY
    return year, month + 1


def _groups(items, width):
    # Wider steps have the same grouping but may exceed the VM's range limit.
    width = max(-1, min(_index(width), len(items) + 1))
    groups = []
    for start in range(0, len(items), width):
        groups.append(items[start:start + width])
    return groups


def _unpack(items, count):
    # Consume at most one item beyond the requested arity, as unpacking does.
    source = iter(items)
    values = []
    for unused in range(count):
        try:
            values.append(next(source))
        except StopIteration:
            raise ValueError("not enough values to unpack")
    try:
        next(source)
    except StopIteration:
        return values
    raise ValueError("too many values to unpack")


def timegm(tuple):
    """Return the Unix timestamp for a UTC time tuple."""
    fields = _unpack(tuple[:6], 6)
    year = _date_component(fields[0])
    month = _date_component(fields[1])
    _validate_year_month(year, month)
    # Only the first of the month must be valid. The remaining fields are offsets.
    days = _days_before_month(year, month) - _EPOCH_DAYS + fields[2] - 1
    hours = days * 24 + fields[3]
    minutes = hours * 60 + fields[4]
    return minutes * 60 + fields[5]


class Calendar:
    """Provide weekday and week-grid data for the proleptic Gregorian calendar."""

    def __init__(self, firstweekday=0):
        self.firstweekday = firstweekday

    def getfirstweekday(self):
        return self._firstweekday % 7

    def setfirstweekday(self, firstweekday):
        self._firstweekday = firstweekday

    firstweekday = property(getfirstweekday, setfirstweekday)

    def iterweekdays(self):
        """Iterate over the seven weekdays in calendar order."""
        return _CalendarIterator(
            lambda: range(self.firstweekday, self.firstweekday + 7),
            lambda weekday: weekday % 7)

    def itermonthdays(self, year, month):
        """Iterate over day numbers, using zero outside the requested month."""
        def start():
            bounds = monthrange(year, month)
            day1 = bounds[0]
            ndays = bounds[1]
            before = (day1 - self.firstweekday) % 7
            # Read firstweekday again only when entering the trailing padding.
            after = _CalendarIterator(
                lambda: _repeat(0, (self.firstweekday - day1 - ndays) % 7))
            return _chain(_repeat(0, before), range(1, ndays + 1), after)

        return _CalendarIterator(start)

    def itermonthdays2(self, year, month):
        """Iterate over (day, weekday) pairs, with zero for padding days."""
        return _CalendarIterator(
            lambda: enumerate(self.itermonthdays(year, month), self.firstweekday),
            lambda item: (item[1], item[0] % 7))

    def itermonthdays3(self, year, month):
        """Iterate over (year, month, day) triples, including adjacent dates."""
        def start():
            bounds = monthrange(year, month)
            day1 = bounds[0]
            ndays = bounds[1]
            before = (day1 - self.firstweekday) % 7
            after = (self.firstweekday - day1 - ndays) % 7
            previous = _previous_month(year, month)
            end = _monthlen(previous[0], previous[1]) + 1
            previous_days = _CalendarIterator(
                lambda: range(end - before, end),
                lambda day: (previous[0], previous[1], day))
            current_days = _CalendarIterator(
                lambda: range(1, ndays + 1), lambda day: (year, month, day))

            def following_days():
                following = _next_month(year, month)
                return _CalendarIterator(
                    lambda: range(1, after + 1),
                    lambda day: (following[0], following[1], day))

            return _chain(previous_days, current_days,
                          _CalendarIterator(following_days))

        return _CalendarIterator(start)

    def itermonthdays4(self, year, month):
        """Iterate over (year, month, day, weekday) tuples."""
        def with_weekday(item):
            index = item[0]
            date = _unpack(item[1], 3)
            return date[0], date[1], date[2], (self.firstweekday + index) % 7

        return _CalendarIterator(
            lambda: enumerate(self.itermonthdays3(year, month)), with_weekday)

    def monthdayscalendar(self, year, month):
        """Return the month as lists of day numbers, one list per week."""
        return _groups(list(self.itermonthdays(year, month)), 7)

    def monthdays2calendar(self, year, month):
        """Return the month as week lists of (day, weekday) pairs."""
        return _groups(list(self.itermonthdays2(year, month)), 7)

    def yeardayscalendar(self, year, width=3):
        """Return month grids grouped into rows of up to width months."""
        months = []
        for month in range(JANUARY, DECEMBER + 1):
            months.append(self.monthdayscalendar(year, month))
        return _groups(months, width)

    def yeardays2calendar(self, year, width=3):
        """Return (day, weekday) month grids in rows of up to width months."""
        months = []
        for month in range(JANUARY, DECEMBER + 1):
            months.append(self.monthdays2calendar(year, month))
        return _groups(months, width)


def _format_columns(columns, width, separator):
    centered = []
    for column in columns:
        try:
            centered.append(column.center(width))
        except StopIteration:
            raise RuntimeError("generator raised StopIteration")
    return separator.join(centered).rstrip()


class TextCalendar(Calendar):
    """Render an English plain-text calendar."""

    def formatday(self, day, weekday, width):
        if day == 0:
            return "".center(width)
        if not isinstance(day, (int, float)):
            raise TypeError("day must be a real number")
        return str(int(day)).rjust(2).center(width)

    def formatweek(self, theweek, width):
        days = []
        for entry in theweek:
            try:
                pair = _unpack(entry, 2)
                days.append(self.formatday(pair[0], pair[1], width))
            except StopIteration:
                raise RuntimeError("generator raised StopIteration")
        return " ".join(days)

    def prweek(self, theweek, width):
        print(self.formatweek(theweek, width), end="")

    def formatweekday(self, day, width):
        names = _day_name if width >= 9 else _day_abbr
        day = _index(day)
        if not -len(names) <= day < len(names):
            raise IndexError("weekday index out of range")
        return names[day][:width].center(width)

    def formatweekheader(self, width):
        names = []
        for day in self.iterweekdays():
            try:
                names.append(self.formatweekday(day, width))
            except StopIteration:
                raise RuntimeError("generator raised StopIteration")
        return " ".join(names)

    def formatmonthname(self, theyear, themonth, width, withyear=True):
        _validate_month(themonth)
        name = _month_name[themonth]
        if withyear:
            name += " " + repr(theyear)
        return name.center(width)

    def formatmonth(self, theyear, themonth, w=0, l=0):
        w = max(2, w)
        l = max(1, l)
        title = self.formatmonthname(theyear, themonth, 7 * (w + 1) - 1).rstrip()
        newline = "".ljust(l, "\n")
        lines = [title, self.formatweekheader(w).rstrip()]
        for week in self.monthdays2calendar(theyear, themonth):
            lines.append(self.formatweek(week, w).rstrip())
        return newline.join(lines) + newline

    def prmonth(self, theyear, themonth, w=0, l=0):
        print(self.formatmonth(theyear, themonth, w, l), end="")

    def formatyear(self, theyear, w=2, l=1, c=6, m=3):
        w = max(2, w)
        l = max(1, l)
        c = max(2, c)
        colwidth = (w + 1) * 7 - 1
        title = repr(theyear).center(colwidth * m + c * (m - 1)).rstrip()
        newline = "".ljust(l, "\n")
        lines = [title]
        header = self.formatweekheader(w)
        for entry in enumerate(self.yeardays2calendar(theyear, m)):
            index = entry[0]
            row = entry[1]
            separator = "".ljust(c)
            names = []
            headers = []
            for month in range(m * index + 1, min(m * (index + 1) + 1, 13)):
                headers.append(header)
                try:
                    name = self.formatmonthname(theyear, month, colwidth, False)
                    names.append(name.center(colwidth))
                except StopIteration:
                    raise RuntimeError("generator raised StopIteration")
            lines.append("")
            lines.append(separator.join(names).rstrip())
            lines.append(_format_columns(headers, colwidth, separator))

            heights = []
            for weeks in row:
                try:
                    heights.append(len(weeks))
                except StopIteration:
                    raise RuntimeError("generator raised StopIteration")
            for week in range(max(heights)):
                columns = []
                for weeks in row:
                    if week < len(weeks):
                        columns.append(self.formatweek(weeks[week], w))
                    else:
                        columns.append("")
                lines.append(_format_columns(columns, colwidth, separator))
        return newline.join(lines) + newline

    def pryear(self, theyear, w=0, l=0, c=6, m=3):
        print(self.formatyear(theyear, w, l, c, m), end="")


def _clip_html_slice_component(value):
    if value is None:
        return None
    return max(-_maxsize - 1, min(_index(value), _maxsize))


def _has_builtin_weekday_indexing(items):
    if not isinstance(items, (list, tuple, str)):
        return False
    # Inspect the definition without invoking a custom descriptor again.
    for cls in items.__class__.__mro__:
        try:
            getitem = cls.__dict__["__getitem__"]
        except KeyError:
            continue
        return (getitem is list.__getitem__ or getitem is tuple.__getitem__
                or getitem is str.__getitem__)
    return False


def _html_weekday_item(items, day):
    try:
        return items[day]
    except OverflowError:
        # Normalize overflow from builtin indexing and preserve custom lookup errors.
        if not _has_builtin_weekday_indexing(items):
            raise
        if isinstance(day, int):
            raise IndexError("weekday index out of range")
        if isinstance(day, slice):
            # Saturated bounds and strides select the same items in builtin sequences.
            step = _clip_html_slice_component(day.step)
            start = _clip_html_slice_component(day.start)
            stop = _clip_html_slice_component(day.stop)
            return items[slice(start, stop, step)]
        raise


class HTMLCalendar(Calendar):
    """Render an English calendar as HTML tables."""

    cssclasses = ["mon", "tue", "wed", "thu", "fri", "sat", "sun"]
    cssclasses_weekday_head = cssclasses
    cssclass_noday = "noday"
    cssclass_month_head = "month"
    cssclass_month = "month"
    cssclass_year_head = "year"
    cssclass_year = "year"

    def formatday(self, day, weekday):
        if day == 0:
            return '<td class="' + str(self.cssclass_noday) + '">&nbsp;</td>'
        cssclass = str(_html_weekday_item(self.cssclasses, weekday))
        if not isinstance(day, (int, float)):
            raise TypeError("day must be a real number")
        return '<td class="' + cssclass + '">' + str(int(day)) + '</td>'

    def formatweek(self, theweek):
        cells = []
        for entry in theweek:
            try:
                pair = _unpack(entry, 2)
                cells.append(self.formatday(pair[0], pair[1]))
            except StopIteration:
                raise RuntimeError("generator raised StopIteration")
        return '<tr>' + "".join(cells) + '</tr>'

    def formatweekday(self, day):
        cssclass = _html_weekday_item(self.cssclasses_weekday_head, day)
        name = _html_weekday_item(_day_abbr, day)
        if isinstance(day, slice):
            # CPython's localized abbreviation sequence returns a list for slices.
            name = list(name)
        return '<th class="' + str(cssclass) + '">' + str(name) + '</th>'

    def formatweekheader(self):
        cells = []
        for day in self.iterweekdays():
            try:
                cells.append(self.formatweekday(day))
            except StopIteration:
                raise RuntimeError("generator raised StopIteration")
        return '<tr>' + "".join(cells) + '</tr>'

    def formatmonthname(self, theyear, themonth, withyear=True):
        _validate_month(themonth)
        withyear = bool(withyear)
        name = _month_name[themonth]
        if withyear:
            name += " " + str(theyear)
        return ('<tr><th colspan="7" class="' + str(self.cssclass_month_head)
                + '">' + name + '</th></tr>')

    def formatmonth(self, theyear, themonth, withyear=True):
        table = ['<table border="0" cellpadding="0" cellspacing="0" class="'
                 + str(self.cssclass_month) + '">\n',
                 self.formatmonthname(theyear, themonth, withyear=withyear), "\n",
                 self.formatweekheader(), "\n"]
        for week in self.monthdays2calendar(theyear, themonth):
            table.append(self.formatweek(week))
            table.append("\n")
        table.append("</table>\n")
        return "".join(table)

    def formatyear(self, theyear, width=3):
        width = max(width, 1)
        table = ['<table border="0" cellpadding="0" cellspacing="0" class="'
                 + str(self.cssclass_year) + '">\n']
        heading_class = self.cssclass_year_head
        # Render the heading before requiring an integer step, as CPython does.
        table.append('<tr><th colspan="' + str(int(width)) + '" class="'
                     + str(heading_class) + '">' + str(theyear) + '</th></tr>')
        # Keep the requested colspan but bound the step for CloverVM's range.
        step = min(_index(width), DECEMBER)
        for start in range(JANUARY, DECEMBER + 1, step):
            table.append("<tr>")
            for month in range(start, min(start + step, DECEMBER + 1)):
                table.append("<td>")
                table.append(self.formatmonth(theyear, month, withyear=False))
                table.append("</td>")
            table.append("</tr>")
        table.append("</table>")
        return "".join(table)


_default_calendar = TextCalendar()
month = _default_calendar.formatmonth
prmonth = _default_calendar.prmonth
calendar = _default_calendar.formatyear
prcal = _default_calendar.pryear
weekheader = _default_calendar.formatweekheader


def firstweekday():
    """Return the current first weekday, Monday=0."""
    return _default_calendar.firstweekday


def setfirstweekday(firstweekday):
    """Set the first weekday, validating the inclusive range 0 through 6."""
    # Like CPython, accept in-range floats here; grid generation requires
    # integral padding counts and rejects them there.
    if not MONDAY <= firstweekday <= SUNDAY:
        raise IllegalWeekdayError(firstweekday)
    _default_calendar.firstweekday = firstweekday


def monthcalendar(year, month):
    """Return fresh seven-day week lists, with zeroes outside this month."""
    bounds = monthrange(year, month)
    day1 = bounds[0]
    ndays = bounds[1]
    before = (day1 - _default_calendar.firstweekday) % 7
    # This API needs the whole grid, so fill it directly from ranges.
    days = []
    for unused in range(before):
        days.append(0)
    for day in range(1, ndays + 1):
        days.append(day)
    after = (_default_calendar.firstweekday - day1 - ndays) % 7
    for unused in range(after):
        days.append(0)
    weeks = []
    for start in range(0, len(days), 7):
        weeks.append(days[start:start + 7])
    return weeks
