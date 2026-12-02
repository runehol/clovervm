result = 0
try:
    raise ValueError
    result = 1
except:
    result = 7
assert result == 7

result = 0
try:
    result = 3
except:
    result = 7
assert result == 3

result = 0
try:
    raise NameError
except NameError:
    result = 7
assert result == 7

result = 0
try:
    raise NameError
except Exception:
    result = 7
assert result == 7

result = 0
try:
    try:
        raise NameError
    except ValueError:
        result = 1
except:
    result = 7
assert result == 7

result = 0
try:
    raise NameError
except ValueError:
    result = 1
except NameError:
    result = 7
except:
    result = 2
assert result == 7

result = 0
try:
    raise TypeError
except ValueError:
    result = 1
except NameError:
    result = 2
except:
    result = 7
assert result == 7

result = 0
try:
    try:
        raise ValueError
    except:
        raise TypeError
except TypeError:
    result = 7
assert result == 7


# return, break, and continue interact with finally cleanup and override pending exits.
def return_overrides_exception():
    try:
        raise ValueError
    finally:
        return 7


assert return_overrides_exception() == 7

result = 0
for x in range(3):
    try:
        raise ValueError
    finally:
        result = 9
        break
assert result + x == 9

result = 0
for x in range(3):
    result += 1
    try:
        raise ValueError
    finally:
        continue
    result = 99
assert result == 3

result = 0


def return_runs_finally():
    global result
    try:
        return 1
    finally:
        result = 2


assert return_runs_finally() + result * 10 == 21


def finally_return_overrides_return():
    try:
        return 1
    finally:
        return 2


assert finally_return_overrides_return() == 2

result = 0
for x in range(3):
    try:
        break
    finally:
        result += 10
assert result + x == 10

result = 0
try:
    for x in range(3):
        try:
            break
        finally:
            result += 10
    result += 1
finally:
    result += 100
assert result == 111

result = 0
for x in range(3):
    try:
        continue
    finally:
        result += 1
    result = 99
assert result == 3

result = 0


def finally_break_overrides_return(should_break):
    for outer in (0,):
        try:
            for inner in (0,):
                return 1
        finally:
            if should_break:
                break
    else:
        return 0
    return 2


assert finally_break_overrides_return(True) == 2
assert finally_break_overrides_return(False) == 1


def nested_cleanup_runs_before_finally_break(events):
    for outer in (0,):
        try:
            for inner in (0,):
                return 1
            events.append("after inner")
        finally:
            try:
                break
            finally:
                events.append("cleanup")
    return 2


events = []
assert nested_cleanup_runs_before_finally_break(events) == 2
assert events == ["cleanup"]


def finally_continue_from_loop_else(events):
    for outer in range(2):
        while False:
            pass
        else:
            try:
                while True:
                    return -1
            finally:
                events.append(outer)
                continue
        return -2
    else:
        return outer


events = []
assert finally_continue_from_loop_else(events) == 1
assert events == [0, 1]


def recursive_replay_inside_exceptional_finally(events):
    try:
        raise ValueError
    finally:
        for local in (0,):
            try:
                for inner in (0,):
                    try:
                        return 1
                    finally:
                        events.append("inner cleanup")
                        return 3
            finally:
                events.append("outer cleanup")
                break


events = []
try:
    recursive_replay_inside_exceptional_finally(events)
except ValueError:
    events.append("reraised")
assert events == ["inner cleanup", "outer cleanup", "reraised"]


def return_exits_except_before_finally(events):
    try:
        try:
            return 1
        except ValueError:
            events.append("exited handler")
    finally:
        events.append("cleanup")
        raise ValueError


events = []
try:
    return_exits_except_before_finally(events)
except ValueError:
    events.append("propagated")
assert events == ["cleanup", "propagated"]


def enclosing_except_stays_active(events):
    try:
        try:
            try:
                return 1
            finally:
                events.append("inner cleanup")
                raise ValueError
        except ValueError:
            events.append("handler")
            return 2
    finally:
        events.append("outer cleanup")


events = []
assert enclosing_except_stays_active(events) == 2
assert events == ["inner cleanup", "handler", "outer cleanup"]


def raise_while_evaluating_return(events):
    events.append("return expression")
    raise ValueError


def except_range_reopens_after_return(events, take_return):
    try:
        try:
            if take_return:
                return raise_while_evaluating_return(events)
            raise ValueError
        except ValueError:
            events.append("handler")
            return 2
    finally:
        events.append("cleanup")


events = []
assert except_range_reopens_after_return(events, True) == 2
assert events == ["return expression", "handler", "cleanup"]
events = []
assert except_range_reopens_after_return(events, False) == 2
assert events == ["handler", "cleanup"]


def loop_exit_crosses_inner_except(events, take_break):
    try:
        for item in (0,):
            try:
                try:
                    if take_break:
                        break
                    continue
                except ValueError:
                    events.append("exited handler")
            finally:
                events.append("cleanup")
                raise ValueError
    except ValueError:
        events.append("enclosing handler")


for take_break in (False, True):
    events = []
    loop_exit_crosses_inner_except(events, take_break)
    assert events == ["cleanup", "enclosing handler"]


def recursive_replay_leaves_except_exited(events):
    try:
        try:
            try:
                return 1
            except ValueError:
                events.append("exited handler")
        finally:
            events.append("inner cleanup")
            try:
                return 2
            finally:
                events.append("nested cleanup")
    finally:
        events.append("outer cleanup")
        raise ValueError


events = []
try:
    recursive_replay_leaves_except_exited(events)
except ValueError:
    events.append("propagated")
assert events == ["inner cleanup", "nested cleanup", "outer cleanup", "propagated"]


# else and except returns still run finally, including nested cleanup order.
def return_from_else_runs_finally():
    global result
    try:
        pass
    except NameError:
        pass
    else:
        return 4
    finally:
        result = 5


assert return_from_else_runs_finally() + result * 10 == 54

result = 0


def return_from_except_runs_finally():
    global result
    try:
        raise NameError
    except NameError:
        return 6
    finally:
        result = 7


assert return_from_except_runs_finally() + result * 10 == 76

result = 0


def return_runs_nested_finally():
    global result
    try:
        try:
            return 1
        finally:
            result = result * 10 + 2
    finally:
        result = result * 10 + 3


assert return_runs_nested_finally() + result * 10 == 231

result = 0
try:
    raise NameError
except NameError:
    result = 1
finally:
    result += 2
assert result == 3

result = 0
try:
    result = 1
except NameError:
    result = 2
else:
    result += 4
assert result == 5

result = 0
try:
    raise NameError
except NameError:
    result = 2
else:
    result = 99
assert result == 2

result = 0
try:
    result = 1
except NameError:
    result = 2
else:
    result += 4
finally:
    result += 8
assert result == 13

# finally cleanup runs on normal completion and before reraised or replacement exceptions.
result = 0
try:
    result = 1
finally:
    result = 2
assert result == 2

result = 0
try:
    try:
        raise ValueError
    finally:
        result = 2
    cleanup_reraise_caught = False
except ValueError:
    cleanup_reraise_caught = True
assert cleanup_reraise_caught
assert result == 2

result = 0


def return_then_raise_from_finally():
    global result
    try:
        return 1
    finally:
        result += 1
        raise ValueError


try:
    return_then_raise_from_finally()
    return_cleanup_raised = False
except ValueError:
    return_cleanup_raised = True
assert return_cleanup_raised
assert result == 1


# A transfer out of an except body restores the context enclosing the finally.
def replay_after_handler(take_return, inner):
    try:
        try:
            raise inner
        except ValueError:
            if take_return:
                return 1
            raise
    finally:
        raise


inner = ValueError("inner")
try:
    replay_after_handler(True, inner)
except RuntimeError as exc:
    assert str(exc) == "No active exception to reraise"
else:
    assert False

# The branch without the return still reraises from the handler.
try:
    replay_after_handler(False, inner)
except ValueError as exc:
    assert exc is inner
else:
    assert False


def replay_with_enclosing_handler(outer, inner, replace):
    try:
        raise outer
    except LookupError:
        try:
            try:
                raise inner
            except ValueError as caught:
                if False:
                    raise  # Force a saved exception register in the inner handler.
                return 1
        finally:
            if replace:
                raise TypeError
            raise


outer = LookupError("outer")
try:
    replay_with_enclosing_handler(outer, inner, False)
except LookupError as exc:
    assert exc is outer
else:
    assert False

try:
    replay_with_enclosing_handler(outer, inner, True)
except TypeError as exc:
    assert exc.__context__ is outer
else:
    assert False


# A nested cleanup can see the incoming exception of an enclosing finally,
# while a cleanup reached by leaving that exceptional finally cannot.
def replay_inside_exceptional_finally(inner):
    try:
        raise inner
    finally:
        try:
            return 1
        finally:
            raise


def replay_outside_exceptional_finally(inner):
    try:
        try:
            raise inner
        finally:
            return 1
    finally:
        raise


try:
    replay_inside_exceptional_finally(inner)
except ValueError as exc:
    assert exc is inner
else:
    assert False

try:
    replay_outside_exceptional_finally(inner)
except RuntimeError as exc:
    assert str(exc) == "No active exception to reraise"
else:
    assert False

result = 0
try:
    try:
        raise ValueError
    except NameError:
        result = 1
    finally:
        result = 2
    unmatched_handler_raised = False
except ValueError:
    unmatched_handler_raised = True
assert unmatched_handler_raised
assert result == 2

result = 0
try:
    try:
        raise NameError
    except NameError:
        raise ValueError
    finally:
        result = 2
    handler_reraise_caught = False
except ValueError:
    handler_reraise_caught = True
assert handler_reraise_caught
assert result == 2

try:
    try:
        pass
    except ValueError:
        assert False
    else:
        raise ValueError
    else_exception_escaped = False
except ValueError:
    else_exception_escaped = True
assert else_exception_escaped

result = 0
try:
    try:
        pass
    except NameError:
        result = 1
    else:
        raise ValueError
    finally:
        result = 2
    else_cleanup_raised = False
except ValueError:
    else_cleanup_raised = True
assert else_cleanup_raised
assert result == 2

# Import exception classes have the builtin hierarchy used by except matching.
assert ImportError.__mro__[1] is Exception
assert ModuleNotFoundError.__mro__[1] is ImportError
assert ModuleNotFoundError.__mro__[2] is Exception

try:
    raise ModuleNotFoundError
except ImportError:
    module_not_found_caught = True
else:
    module_not_found_caught = False
assert module_not_found_caught

result = 0
try:
    raise NameError
except NameError as e:
    e = 7
    result = e
assert result == 7

result = 0
try:
    try:
        raise NameError
    except NameError as e:
        e = TypeError
        raise
except NameError:
    result = 7
assert result == 7

result = 0
try:
    try:
        raise NameError
    except NameError:
        raise
except NameError:
    result = 7
assert result == 7

result = 0
try:
    raise ValueError
except:
    try:
        raise
    except ValueError:
        result = 7
assert result == 7

result = 0
try:
    try:
        raise ValueError
    except:
        try:
            raise TypeError
        except TypeError:
            raise
except TypeError:
    result = 7
assert result == 7


# KeyboardInterrupt is a direct BaseException subclass, not an Exception.
assert issubclass(KeyboardInterrupt, BaseException)
assert not issubclass(KeyboardInterrupt, Exception)
interrupt = KeyboardInterrupt('interrupted')
assert interrupt.args == ('interrupted',)
assert str(interrupt) == 'interrupted'
caught = False
try:
    try:
        raise interrupt
    except Exception:
        assert False
except KeyboardInterrupt as error:
    assert error is interrupt
    caught = True
assert caught
