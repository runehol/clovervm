# Run against CPython 3.14 in the C locale and against CloverVM.

import calendar


def raises(error, function, /, *args, **kwargs):
    try:
        function(*args, **kwargs)
    except error as caught:
        return caught
    raise AssertionError("expected exception")


def test_helpers():
    assert "HTMLCalendar" in calendar.__all__
    cal = calendar.HTMLCalendar(firstweekday=-1)
    assert isinstance(cal, calendar.Calendar)
    assert cal.formatday(day=0, weekday=None) == '<td class="noday">&nbsp;</td>'
    assert cal.formatday(0.5, 0) == '<td class="mon">0</td>'
    assert cal.formatday(-1.5, -1) == '<td class="sun">-1</td>'
    assert cal.formatday(True, True) == '<td class="tue">1</td>'
    assert cal.formatweekday(day=-7) == '<th class="mon">Mon</th>'
    assert cal.formatweekday(-1) == '<th class="sun">Sun</th>'
    assert cal.formatweekday(True) == '<th class="tue">Tue</th>'
    assert cal.formatweekday(slice(0, 2)) == (
        """<th class="['mon', 'tue']">['Mon', 'Tue']</th>""")
    large = 2**80
    assert cal.formatweekday(slice(-large, large)) == cal.formatweekday(slice(None))
    assert cal.formatweekday(slice(None, None, -large)) == cal.formatweekday(slice(6, 7))
    raises(ValueError, cal.formatweekday, slice(large, None, 0))
    raises(TypeError, cal.formatweekday, slice(large, "bad bound"))
    assert cal.formatweek(theweek=iter([iter((0, 6)), (1, 0)])) == (
        '<tr><td class="noday">&nbsp;</td><td class="mon">1</td></tr>')
    assert cal.formatweek([]) == '<tr></tr>'
    assert cal.formatweekheader() == (
        '<tr><th class="sun">Sun</th><th class="mon">Mon</th>'
        + '<th class="tue">Tue</th><th class="wed">Wed</th>'
        + '<th class="thu">Thu</th><th class="fri">Fri</th><th class="sat">Sat</th></tr>')
    assert cal.formatmonthname(theyear=0, themonth=2) == (
        '<tr><th colspan="7" class="month">February 0</th></tr>')
    assert cal.formatmonthname(None, True, withyear=False) == (
        '<tr><th colspan="7" class="month">January</th></tr>')

    for day in (-8, 7, 2**80):
        raises(IndexError, cal.formatweekday, day)
        raises(IndexError, cal.formatday, 1, day)
    raises(TypeError, cal.formatweekday, 1.0)
    raises(TypeError, cal.formatday, 1, 1.0)
    raises(TypeError, cal.formatday, "1", 0)
    raises(ValueError, cal.formatweek, [(1,)])
    raises(ValueError, cal.formatweek, [(1, 2, 3)])
    raises(TypeError, cal.formatweek, [1])
    for month in (-1, 0, 13):
        for formatter in (cal.formatmonthname, cal.formatmonth):
            error = raises(calendar.IllegalMonthError, formatter, 0, month)
            assert error.month == month
    raises(TypeError, cal.formatmonthname, 0, 1.0)
    raises(TypeError, cal.formatmonth, 2024, 1.0)
    raises(TypeError, calendar.HTMLCalendar(0.5).formatweekheader)


class _ItemLookup:
    def __get__(self, instance, owner):
        assert instance is not None
        return self.lookup

    def lookup(self, day):
        raise OverflowError("from the bound lookup")


class _DescriptorLabels(list):
    __getitem__ = _ItemLookup()


def test_css():
    class Styled(calendar.HTMLCalendar):
        cssclasses = ["day mon", "day tue", "day wed", "day thu",
                      "day fri", "day sat", "day sun"]
        cssclass_noday = "blank & empty"
        cssclass_month_head = "month-heading hidden"
        cssclass_month = "month-table compact"
        cssclass_year_head = "year-heading"
        cssclass_year = "year-table"

    base = calendar.HTMLCalendar
    assert base.cssclasses is base.cssclasses_weekday_head
    cal = Styled()
    original_monday = base.cssclasses[0]
    try:
        base.cssclasses[0] = "weekday altered"
        assert cal.formatweekday(0) == '<th class="weekday altered">Mon</th>'
        assert cal.formatday(1, 0) == '<td class="day mon">1</td>'
    finally:
        base.cssclasses[0] = original_monday

    cal.cssclasses_weekday_head = ["first", "second", "third", "fourth",
                                   "fifth", "sixth", "seventh"]
    assert cal.formatweekday(0) == '<th class="first">Mon</th>'
    assert cal.formatday(0, 0) == '<td class="blank & empty">&nbsp;</td>'
    assert cal.formatmonthname(2024, 1) == (
        '<tr><th colspan="7" class="month-heading hidden">January 2024</th></tr>')
    assert cal.formatmonth(2024, 1).startswith(
        '<table border="0" cellpadding="0" cellspacing="0" class="month-table compact">\n')
    assert cal.formatyear(2024).startswith(
        '<table border="0" cellpadding="0" cellspacing="0" class="year-table">\n'
        + '<tr><th colspan="3" class="year-heading">2024</th></tr>')
    cal.cssclass_noday = "instance"
    assert cal.formatday(0, 0) == '<td class="instance">&nbsp;</td>'

    class InheritedLabels(list):
        def __len__(self):
            raise AssertionError("builtin indexing should use the actual list size")

    cal.cssclasses = InheritedLabels(["mon", "tue", "wed", "thu", "fri", "sat", "sun"])
    cal.cssclasses_weekday_head = cal.cssclasses
    raises(IndexError, cal.formatday, 1, 2**80)
    raises(IndexError, cal.formatweekday, 2**80)
    assert cal.formatweekday(slice(0, 2**80)) == cal.formatweekday(slice(None))

    class Labels(list):
        def __getitem__(self, day):
            if day == 2**80:
                raise OverflowError("from CSS lookup")
            return "custom " + str(day)

    cal.cssclasses = Labels()
    assert cal.formatday(1, -1) == '<td class="custom -1">1</td>'
    error = raises(OverflowError, cal.formatday, 1, 2**80)
    assert str(error) == "from CSS lookup"

    cal.cssclasses = _DescriptorLabels()
    error = raises(OverflowError, cal.formatday, 1, 0)
    assert str(error) == "from the bound lookup"


def test_exact_month_and_rollover():
    cal = calendar.HTMLCalendar()
    expected = (
        '<table border="0" cellpadding="0" cellspacing="0" class="month">\n'
        + '<tr><th colspan="7" class="month">February 2021</th></tr>\n'
        + '<tr><th class="mon">Mon</th><th class="tue">Tue</th><th class="wed">Wed</th>'
        + '<th class="thu">Thu</th><th class="fri">Fri</th><th class="sat">Sat</th>'
        + '<th class="sun">Sun</th></tr>\n'
        + '<tr><td class="mon">1</td><td class="tue">2</td><td class="wed">3</td>'
        + '<td class="thu">4</td><td class="fri">5</td><td class="sat">6</td>'
        + '<td class="sun">7</td></tr>\n'
        + '<tr><td class="mon">8</td><td class="tue">9</td><td class="wed">10</td>'
        + '<td class="thu">11</td><td class="fri">12</td><td class="sat">13</td>'
        + '<td class="sun">14</td></tr>\n'
        + '<tr><td class="mon">15</td><td class="tue">16</td><td class="wed">17</td>'
        + '<td class="thu">18</td><td class="fri">19</td><td class="sat">20</td>'
        + '<td class="sun">21</td></tr>\n'
        + '<tr><td class="mon">22</td><td class="tue">23</td><td class="wed">24</td>'
        + '<td class="thu">25</td><td class="fri">26</td><td class="sat">27</td>'
        + '<td class="sun">28</td></tr>\n'
        + '</table>\n')
    assert cal.formatmonth(theyear=2021, themonth=2) == expected
    assert cal.formatmonth(2021, 2, withyear=False) == expected.replace("February 2021", "February")

    cal.firstweekday = 13
    for cycle in ((-1, 2399), (0, 2000), (9999, 2399), (10000, 2000)):
        edge = cycle[0]
        mapped = cycle[1]
        for month in (1, 2, 12):
            assert cal.formatmonth(edge, month, False) == cal.formatmonth(mapped, month, False)
    assert '<td class="noday">&nbsp;</td>' in cal.formatmonth(10000, 1)
    assert '<td class="tue">29</td>' in cal.formatmonth(0, 2)


def test_dispatch_and_width():
    class Month(calendar.HTMLCalendar):
        def formatmonthname(self, theyear, themonth, *, withyear):
            self.calls.append(("title", theyear, themonth, withyear))
            return "title"

        def iterweekdays(self):
            self.calls.append("weekdays")
            return iter([5])

        def formatweekday(self, day):
            self.calls.append(("weekday", day))
            return "weekday"

        def monthdays2calendar(self, year, month):
            self.calls.append(("grid", year, month))
            return [[(2, 5)]]

        def formatday(self, day, weekday):
            self.calls.append(("day", day, weekday))
            return "day"

    cal = Month()
    cal.calls = []
    assert cal.formatmonth(0, 12, withyear=False) == (
        '<table border="0" cellpadding="0" cellspacing="0" class="month">\n'
        + 'title\n<tr>weekday</tr>\n<tr>day</tr>\n</table>\n')
    assert cal.calls == [("title", 0, 12, False), "weekdays", ("weekday", 5),
                         ("grid", 0, 12), ("day", 2, 5)]

    class Year(calendar.HTMLCalendar):
        def formatmonth(self, theyear, themonth, *, withyear):
            self.calls.append((theyear, themonth, withyear))
            return str(themonth)

    cal = Year()
    cal.calls = []
    expected_calls = []
    for month in range(1, 13):
        expected_calls.append((0, month, False))
    for case in ((-2, 1), (0, 1), (False, 1), (0.5, 1), (True, 1),
                 (3, 3), (5, 5), (12, 12), (13, 13), (2**80, 2**80)):
        width = case[0]
        columns = case[1]
        cal.calls.clear()
        rows = []
        for start in range(1, 13, min(columns, 12)):
            cells = []
            for month in range(start, min(start + columns, 13)):
                cells.append("<td>" + str(month) + "</td>")
            rows.append("<tr>" + "".join(cells) + "</tr>")
        assert cal.formatyear(theyear=0, width=width) == (
            '<table border="0" cellpadding="0" cellspacing="0" class="year">\n'
            + '<tr><th colspan="' + str(columns) + '" class="year">0</th></tr>'
            + "".join(rows) + '</table>')
        assert cal.calls == expected_calls
    assert cal.formatyear(0) == cal.formatyear(0, 3)
    for width in (1.0, 2.5, None, "3"):
        raises(TypeError, cal.formatyear, 0, width)

    class Stops(calendar.HTMLCalendar):
        def formatday(self, day, weekday):
            raise StopIteration

        def formatweekday(self, day):
            raise StopIteration

    cal = Stops()
    assert str(raises(RuntimeError, cal.formatweek, [(1, 0)])) == "generator raised StopIteration"
    assert str(raises(RuntimeError, cal.formatweekheader)) == "generator raised StopIteration"


test_helpers()
test_css()
test_exact_month_and_rollover()
test_dispatch_and_width()
