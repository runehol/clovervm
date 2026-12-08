# Run against CPython 3.14 and CloverVM.

import calendar


def raises(error, function, /, *args, **kwargs):
    try:
        function(*args, **kwargs)
    except error as caught:
        return caught
    raise AssertionError("expected exception")


def test_week_starts_and_grids():
    calendar.setfirstweekday(calendar.SUNDAY)
    try:
        assert calendar.Calendar().firstweekday == 0
        assert calendar.TextCalendar().firstweekday == 0
        assert calendar.monthcalendar(1999, 2)[0] == [0, 1, 2, 3, 4, 5, 6]
        cal = calendar.Calendar(firstweekday=-1)
        assert cal.getfirstweekday() == 6
        cal.setfirstweekday(15)
        assert cal.firstweekday == 1
        cal.firstweekday = True
        assert cal.firstweekday == 1
        assert calendar.firstweekday() == 6
        raises(calendar.IllegalWeekdayError, calendar.setfirstweekday, -1)
        assert calendar.firstweekday() == 6
    finally:
        calendar.setfirstweekday(calendar.MONDAY)

    zeroes = [0, 0, 0, 0, 0, 0]
    for start in range(7):
        cal = calendar.Calendar(start)
        weekdays = list(range(start, 7)) + list(range(start))
        assert list(cal.iterweekdays()) == weekdays
        days = list(cal.itermonthdays(year=2024, month=2))
        pairs = list(cal.itermonthdays2(2024, 2))
        assert len(days) == len(pairs)
        assert len(days) % 7 == 0
        before = (3 - start) % 7
        assert days[:before] == zeroes[:before]
        assert days[before:before + 29] == list(range(1, 30))
        assert days[before + 29:] == zeroes[:(start - 3 - 29) % 7]
        for i in range(len(days)):
            assert pairs[i] == (days[i], weekdays[i % 7])
        assert cal.monthdayscalendar(2024, 2)[0] == days[:7]
        assert cal.monthdays2calendar(2024, 2)[-1] == pairs[-7:]
        calendar.setfirstweekday(start)
        try:
            assert calendar.monthcalendar(2024, 2) == cal.monthdayscalendar(2024, 2)
        finally:
            calendar.setfirstweekday(calendar.MONDAY)

    cal = calendar.Calendar()
    short_month = cal.monthdayscalendar(1999, 2)
    assert len(short_month) == 4
    short_month[0][0] = -99
    assert short_month[1][0] == 8
    assert cal.monthdayscalendar(1999, 2)[0][0] == 1
    assert len(cal.monthdayscalendar(2024, 9)) == 6
    year = cal.yeardayscalendar(2024, width=5)
    assert [len(year[0]), len(year[1]), len(year[2])] == [5, 5, 2]
    assert year[2][1] == cal.monthdayscalendar(2024, 12)
    pairs = cal.yeardays2calendar(2024)
    assert len(pairs) == 4
    assert pairs[0][1] == cal.monthdays2calendar(2024, 2)
    assert cal.yeardayscalendar(2024, -1) == []
    assert cal.yeardayscalendar(2024, -10**40) == []
    assert len(cal.yeardays2calendar(2024, 13)[0]) == 12
    assert len(cal.yeardays2calendar(2024, 10**40)[0]) == 12
    raises(ValueError, cal.yeardayscalendar, 2024, 0)
    raises(TypeError, cal.yeardays2calendar, 2024, 2.5)


def test_adjacent_dates():
    cal = calendar.Calendar(6)
    for case in ((1, 1, (0, 12, 31), (1, 2, 3)),
                 (9999, 12, (9999, 11, 28), (10000, 1, 1)),
                 (0, 1, (-1, 12, 26), (0, 2, 5)),
                 (-1, 12, (-1, 11, 28), (0, 1, 1)),
                 (10**40, 12, (10**40, 11, 26), (10**40 + 1, 1, 6))):
        triples = list(cal.itermonthdays3(case[0], case[1]))
        quadruples = list(cal.itermonthdays4(case[0], case[1]))
        assert len(triples) == len(quadruples)
        assert triples[0] == case[2]
        assert triples[-1] == case[3]
        for i in range(len(triples)):
            assert quadruples[i][:3] == triples[i]
            assert quadruples[i][3] == (6 + i) % 7


def test_iterator_timing():
    cal = calendar.Calendar()
    for method in (cal.itermonthdays, cal.itermonthdays2, cal.itermonthdays3,
                   cal.itermonthdays4):
        stream = method("invalid year", 0)
        assert iter(stream) is stream
        assert raises(calendar.IllegalMonthError, next, stream).month == 0
        raises(StopIteration, next, stream)
        stream = method(2024, 2.0)
        raises(TypeError, next, stream)
        raises(StopIteration, next, stream)

    weekdays = cal.iterweekdays()
    cal.firstweekday = 6
    assert next(weekdays) == 6
    cal.firstweekday = 0
    assert list(weekdays) == [0, 1, 2, 3, 4, 5]
    raises(StopIteration, next, weekdays)

    days = cal.itermonthdays(2024, 2)
    pairs = cal.itermonthdays2(2024, 2)
    dates = cal.itermonthdays3(2024, 2)
    dated_weekdays = cal.itermonthdays4(2024, 2)
    cal.firstweekday = 6
    assert next(days) == 0
    assert next(pairs) == (0, 6)
    assert next(dates) == (2024, 1, 28)
    assert next(dated_weekdays) == (2024, 1, 28, 6)
    cal.firstweekday = 0
    # Trailing zeroes use the new setting. The pair labels retain their start.
    assert list(days) == [0, 0, 0] + list(range(1, 30)) + [0, 0, 0]
    tail = list(pairs)
    assert len(tail) == 35
    assert tail[-1] == (0, 6)
    # Triple padding is already fixed. Quadruple labels read each new setting.
    assert len(list(dates)) == 34
    assert next(dated_weekdays) == (2024, 1, 29, 1)
    assert list(dated_weekdays)[-1] == (2024, 3, 2, 6)

    days = cal.itermonthdays(1999, 2)
    assert next(days) == 1
    cal.firstweekday = 1.5
    assert cal.firstweekday == 1.5
    for day in range(2, 29):
        assert next(days) == day
    raises(TypeError, next, days)
    raises(StopIteration, next, days)
    stream = cal.iterweekdays()
    raises(TypeError, next, stream)
    raises(StopIteration, next, stream)


class Override(calendar.TextCalendar):
    def itermonthdays(self, year, month):
        return iter((4, 5))

    def itermonthdays3(self, year, month):
        return iter((iter((year, month, 4)),))

    def formatday(self, day, weekday, width):
        return str(weekday)


class BadStart(calendar.Calendar):
    def itermonthdays(self, year, month):
        raise StopIteration


class Reentrant(calendar.Calendar):
    def read_firstweekday(self):
        raises(ValueError, next, self.stream)
        return 0

    firstweekday = property(read_firstweekday, calendar.Calendar.setfirstweekday)


def test_overrides():
    cal = Override(2)
    assert cal.monthdayscalendar(2000, 1) == [[4, 5]]
    assert cal.monthdays2calendar(2000, 1) == [[(4, 2), (5, 3)]]
    assert list(cal.itermonthdays4(2000, 1)) == [(2000, 1, 4, 2)]
    assert cal.formatweek([iter((4, 2)), (5, 3)], 2) == "2 3"
    raises(ValueError, cal.formatweek, [(4,)], 2)
    raises(ValueError, cal.formatweek, [(4, 2, 0)], 2)
    stream = BadStart().itermonthdays2(2024, 2)
    raises(RuntimeError, next, stream)
    raises(StopIteration, next, stream)
    cal = Reentrant()
    cal.stream = cal.iterweekdays()
    assert list(cal.stream) == list(range(7))


def test_text():
    cal = calendar.TextCalendar(6)
    assert cal.formatday(0, None, 3) == "   "
    assert cal.formatday(1, None, 1) == " 1"
    assert cal.formatday(1.9, None, 5) == "   1 "
    assert cal.formatday(-1.9, None, 5) == "  -1 "
    raises(TypeError, cal.formatday, "1", 0, 2)
    assert cal.formatweekday(2, -1) == "We"
    assert cal.formatweekday(2, 8) == "  Wed   "
    assert cal.formatweekday(2, 9) == "Wednesday"
    assert cal.formatweekday(-7, 2) == "Mo"
    assert cal.formatweekday(-1, 9) == cal.formatweekday(6, 9)
    for day in (-10**50, -8, 7, 10**50):
        raises(IndexError, cal.formatweekday, day, 4)
        raises(IndexError, cal.formatweekday, day, 9)
    raises(TypeError, cal.formatweekday, 2.0, 4)
    assert cal.formatweekheader(2) == "Su Mo Tu We Th Fr Sa"
    assert cal.formatweekheader(9) == ("  Sunday    Monday   Tuesday  Wednesday"
                                      + "  Thursday   Friday   Saturday")
    assert cal.formatmonthname(-1, 2, 4) == "February -1"
    assert cal.formatmonthname(2024, 2, 10, withyear=False) == " February "
    assert raises(calendar.IllegalMonthError, cal.formatmonth, 2024, 13).month == 13
    raises(TypeError, cal.formatmonthname, 2024, 2.0, 10)
    assert cal.formatmonth(theyear=2024, themonth=2) == (
        "   February 2024\n"
        + "Su Mo Tu We Th Fr Sa\n"
        + "             1  2  3\n"
        + " 4  5  6  7  8  9 10\n"
        + "11 12 13 14 15 16 17\n"
        + "18 19 20 21 22 23 24\n"
        + "25 26 27 28 29\n")
    assert cal.formatmonth(2024, 2, w=4, l=2) == (
        "          February 2024\n\n"
        + "Sun  Mon  Tue  Wed  Thu  Fri  Sat\n\n"
        + "                      1    2    3\n\n"
        + "  4    5    6    7    8    9   10\n\n"
        + " 11   12   13   14   15   16   17\n\n"
        + " 18   19   20   21   22   23   24\n\n"
        + " 25   26   27   28   29\n\n")
    assert cal.formatmonth(0, 2, -1, -1).endswith("27 28 29\n")
    year = cal.formatyear(0, w=1, l=0, c=1, m=5).splitlines()
    assert len(year) == 28
    assert year[0] == "".ljust(53) + "0"
    assert year[1] == ""
    assert year[2] == ("      January               February               March"
                       + "                 April                  May")
    assert year[-2] == "26 27 28 29 30        24 25 26 27 28 29 30"
    assert year[-1] == "                      31"
    assert cal.formatyear(0, m=-1) == "0\n"
    assert cal.formatyear(0, m=13).splitlines()[0] == "".ljust(165) + "0"
    raises(ValueError, cal.formatyear, 0, m=0)


def test_print_wrappers():
    calls = []

    def capture(text, *, end):
        calls.append((text, end))

    cal = calendar.TextCalendar(6)
    week = [(1, 0), (0, 1), (2, 2)]
    calendar.print = capture
    try:
        assert cal.prweek(theweek=week, width=2) is None
        assert cal.prmonth(2024, 2, w=4, l=2) is None
        assert cal.pryear(2024, w=3, l=2, c=4, m=5) is None
    finally:
        del calendar.print
    assert calls == [(cal.formatweek(week, 2), ""),
                     (cal.formatmonth(2024, 2, 4, 2), ""),
                     (cal.formatyear(2024, 3, 2, 4, 5), "")]


test_week_starts_and_grids()
test_adjacent_dates()
test_iterator_timing()
test_overrides()
test_text()
test_print_wrappers()
