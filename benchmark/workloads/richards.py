# Port of Chromium Octane's Richards benchmark, originally by Martin Richards.
# https://github.com/chromium/octane/blob/570ad1ccfe86e3eecba0636c8f932ac08edec517/richards.js
# See Richards-LICENSE in this directory.

IDLE = 0
WORKER = 1
HANDLER_A = 2
HANDLER_B = 3
DEVICE_A = 4
DEVICE_B = 5
DEVICE_PACKET = 0
WORK_PACKET = 1
RUNNING = 0
RUNNABLE = 1
SUSPENDED = 2
HELD = 4
SUSPENDED_RUNNABLE = SUSPENDED | RUNNABLE
DATA_SIZE = 4


class Packet:
    def __init__(self, link, target, kind):
        self.link = link
        self.target = target
        self.kind = kind
        self.index = 0
        self.data = [0, 0, 0, 0]

    def append_to(self, queue):
        self.link = None
        if queue is None:
            return self
        tail = queue
        while tail.link is not None:
            tail = tail.link
        tail.link = self
        return queue


class TaskControlBlock:
    def __init__(self, link, identity, priority, queue, task):
        self.link = link
        self.identity = identity
        self.priority = priority
        self.queue = queue
        self.task = task
        self.state = SUSPENDED if queue is None else SUSPENDED_RUNNABLE

    def run(self):
        packet = None
        if self.state == SUSPENDED_RUNNABLE:
            packet = self.queue
            self.queue = packet.link
            self.state = RUNNING if self.queue is None else RUNNABLE
        return self.task.run(packet)

    def enqueue(self, current, packet):
        if self.queue is None:
            self.queue = packet
            self.state |= RUNNABLE
            if self.priority > current.priority:
                return self
        else:
            self.queue = packet.append_to(self.queue)
        return current


class Scheduler:
    def __init__(self):
        self.blocks = [None, None, None, None, None, None]
        self.head = None
        self.current = None
        self.identity = None
        self.queued = 0
        self.held = 0

    def add(self, identity, priority, queue, task):
        block = TaskControlBlock(self.head, identity, priority, queue, task)
        self.head = block
        self.blocks[identity] = block
        return block

    def schedule(self):
        self.current = self.head
        while self.current is not None:
            block = self.current
            if block.state & HELD or block.state == SUSPENDED:
                self.current = block.link
            else:
                self.identity = block.identity
                self.current = block.run()

    def release(self, identity):
        block = self.blocks[identity]
        block.state &= ~HELD
        if block.priority > self.current.priority:
            return block
        return self.current

    def hold(self):
        self.held += 1
        self.current.state |= HELD
        return self.current.link

    def suspend(self):
        self.current.state |= SUSPENDED
        return self.current

    def queue(self, packet):
        block = self.blocks[packet.target]
        self.queued += 1
        packet.link = None
        packet.target = self.identity
        return block.enqueue(self.current, packet)


class IdleTask:
    def __init__(self, scheduler, count):
        self.scheduler = scheduler
        self.seed = 1
        self.count = count

    def run(self, _packet):
        self.count -= 1
        if self.count == 0:
            return self.scheduler.hold()
        if self.seed & 1:
            self.seed = (self.seed >> 1) ^ 53256  # 0xD008
            return self.scheduler.release(DEVICE_B)
        self.seed >>= 1
        return self.scheduler.release(DEVICE_A)


class DeviceTask:
    def __init__(self, scheduler):
        self.scheduler = scheduler
        self.pending = None

    def run(self, packet):
        if packet is not None:
            self.pending = packet
            return self.scheduler.hold()
        packet = self.pending
        if packet is None:
            return self.scheduler.suspend()
        self.pending = None
        return self.scheduler.queue(packet)


class WorkerTask:
    def __init__(self, scheduler):
        self.scheduler = scheduler
        self.target = HANDLER_A
        self.letter = 0

    def run(self, packet):
        if packet is None:
            return self.scheduler.suspend()
        self.target = HANDLER_B if self.target == HANDLER_A else HANDLER_A
        packet.target = self.target
        packet.index = 0
        for i in range(DATA_SIZE):
            self.letter += 1
            if self.letter > 26:
                self.letter = 1
            packet.data[i] = self.letter
        return self.scheduler.queue(packet)


class HandlerTask:
    def __init__(self, scheduler):
        self.scheduler = scheduler
        self.work = None
        self.devices = None

    def run(self, packet):
        if packet is not None:
            if packet.kind == WORK_PACKET:
                self.work = packet.append_to(self.work)
            else:
                self.devices = packet.append_to(self.devices)
        work = self.work
        if work is not None:
            index = work.index
            if index == DATA_SIZE:
                self.work = work.link
                return self.scheduler.queue(work)
            if self.devices is not None:
                device = self.devices
                self.devices = device.link
                device.index = work.data[index]
                work.index = index + 1
                return self.scheduler.queue(device)
        return self.scheduler.suspend()


def run(count):
    scheduler = Scheduler()
    idle = scheduler.add(IDLE, 0, None, IdleTask(scheduler, count))
    idle.state = RUNNING
    work = Packet(Packet(None, WORKER, WORK_PACKET), WORKER, WORK_PACKET)
    scheduler.add(WORKER, 1000, work, WorkerTask(scheduler))
    for handler in ((HANDLER_A, DEVICE_A, 2000), (HANDLER_B, DEVICE_B, 3000)):
        identity = handler[0]
        device = handler[1]
        priority = handler[2]
        queue = Packet(None, device, DEVICE_PACKET)
        queue = Packet(Packet(queue, device, DEVICE_PACKET), device, DEVICE_PACKET)
        scheduler.add(identity, priority, queue, HandlerTask(scheduler))
    scheduler.add(DEVICE_A, 4000, None, DeviceTask(scheduler))
    scheduler.add(DEVICE_B, 5000, None, DeviceTask(scheduler))
    scheduler.schedule()
    if scheduler.held != 928 or scheduler.queued != 2322:
        raise AssertionError("unexpected Richards counters")
    return 0
