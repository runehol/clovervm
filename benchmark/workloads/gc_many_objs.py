# Adapted from maximecb/plush benchmarks/gc_many_objs.psh at 525f9b0f.
import gc


class Node:
    def __init__(self, val, next):
        self.val = val
        self.next = next


def make_list(n):
    head = None
    for i in range(n):
        head = Node(1, head)
    return head


head = make_list(1_000_000)


def run(n):
    global head
    for i in range(n):
        head = head.next
        head = Node(1, head)
        gc.collect(2)
    return head.val
