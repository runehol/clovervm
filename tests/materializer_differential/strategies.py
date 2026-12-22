"""Bounded, valid materializer inputs for the host Hypothesis campaign."""

from dataclasses import dataclass, field

from hypothesis import strategies as st


KINDS = ("spill_slot", "local_or_temporary", "incoming_parameter", "outgoing_call_argument")


@dataclass
class Locations:
    """Bind a slot's class on first use within an uninterrupted sequence."""

    registers: dict[str, list[str]]
    slots: int
    classes: dict[int, str] = field(default_factory=dict)

    def fork(self):
        return Locations(self.registers, self.slots, self.classes.copy())

    def available(self, cls):
        return [i for i in range(self.slots) if self.classes.get(i, cls) == cls]

    def bind(self, slot, cls):
        self.classes[slot] = cls
        return f"{cls}stack{slot}"

    def arbitrary(self, draw, bound):
        # Select destinations before sources. A slot appears just once in
        # this pool regardless of which class its first access will choose.
        pool = self.registers["x"] + self.registers["d"] + list(range(self.slots))
        destinations = draw(st.lists(st.sampled_from(pool), unique=True, max_size=bound))
        phase = []
        for dst in destinations:
            if isinstance(dst, int):
                cls = self.classes.get(dst) or draw(st.sampled_from("xd"))
                dst = self.bind(dst, cls)
            cls = dst[0]
            src = draw(st.sampled_from(self.registers[cls] + self.available(cls)))
            if isinstance(src, int):
                src = self.bind(src, cls)
            phase.append([dst, src])
        return phase

    def targeted(self, draw, bound):
        cls = draw(st.sampled_from("xd"))
        regs = self.registers[cls]
        slots = self.available(cls)
        choices = ["cycle", "fanout"]
        if bound >= 4:
            choices.append("disjoint")
        if slots:
            choices.append("mixed")
        if len(slots) >= 2:
            choices.append("stack")
        if len(slots) >= 3 and bound >= 3:
            choices.append("blocked")
        kind = draw(st.sampled_from(choices))
        a, b, c, d = draw(st.permutations(regs))
        if kind == "cycle":
            if bound >= 3 and draw(st.booleans()):
                return [[a, b], [b, c], [c, a]]
            return [[a, b], [b, a]]
        if kind == "disjoint":
            return [[a, b], [b, a], [c, d], [d, c]]
        if kind == "fanout":
            src = self.bind(draw(st.sampled_from(slots)), cls) if slots else c
            return [[a, src], [b, src]]
        indices = draw(st.permutations(slots))
        first = self.bind(indices[0], cls)
        if kind == "mixed":
            return [[a, first], [first, a]]
        second = self.bind(indices[1], cls)
        if kind == "stack":
            return [[first, second], [second, first]]
        third = self.bind(indices[2], cls)
        return [[second, first], [third, a], [a, first]]


@st.composite
def valid_fixtures(draw, *, max_blocks=5, max_body=4, max_phases=3, max_assignments=6):
    if max_blocks < 1 or min(max_body, max_phases, max_assignments) < 0:
        raise ValueError("need at least one block and nonnegative body, phase and assignment bounds")

    scratch = {}
    registers = {}
    for cls, name in (("x", "gpr"), ("d", "simd")):
        numbers = draw(st.lists(st.integers(0, 63), min_size=6, max_size=6, unique=True))
        scratch[name] = {"saved": numbers[0], "temporary": numbers[1]}
        registers[cls] = [f"{cls}{n}" for n in numbers[2:]]
    offsets = draw(st.lists(st.integers(-(2**31), 2**31 - 1), max_size=6, unique=True))
    slots = [{"kind": draw(st.sampled_from(KINDS)), "offset": offset} for offset in offsets]

    ids = draw(st.lists(st.integers(0, 65535), min_size=1, max_size=max_blocks, unique=True))
    topology = []
    for block_id in ids:
        targets = draw(st.lists(st.sampled_from(ids), max_size=2))
        topology.append((block_id, draw(st.integers(0, max_body)), targets))

    def fresh():
        return Locations(registers, len(slots))

    def sequence(locations):
        phases = []
        for _ in range(draw(st.integers(0, max_phases))):
            if max_assignments >= 2 and draw(st.booleans()):
                phases.append(locations.targeted(draw, max_assignments))
            else:
                phases.append(locations.arbitrary(draw, max_assignments))
        return phases

    blocks = []
    instruction_id = draw(st.integers(0, 65535))
    for block_id, count, targets in topology:
        locations = fresh()
        entry = sequence(locations)
        body = []
        for _ in range(count):
            body.append({"id": instruction_id, "before": sequence(locations)})
            instruction_id += 1
            locations = fresh()
        kind = ("terminal", "unconditional_branch", "conditional_branch")[len(targets)]
        term = {"kind": kind, "id": instruction_id, "before": sequence(locations)}
        instruction_id += 1
        if targets:
            exit_locations = fresh()
            if max_phases and max_assignments >= 2 and draw(st.booleans()):
                # Repeat an exit swap on just one arm, cancelling it there.
                a, b = draw(st.permutations(registers[draw(st.sampled_from("xd"))]))[:2]
                term["exit"] = [[[a, b], [b, a]]]
                cancel = draw(st.integers(0, len(targets) - 1))
                transfers = [[[[a, b], [b, a]]] if i == cancel else [] for i in range(len(targets))]
            else:
                term["exit"] = sequence(exit_locations)
                transfers = [sequence(exit_locations.fork()) for _ in targets]
            edges = [{"target": target, "transfers": phases}
                     for target, phases in zip(targets, transfers)]
            if len(edges) == 1:
                term.update(edges[0])
            else:
                term["true"], term["false"] = edges
        blocks.append({"id": block_id, "entry": entry, "body": body, "terminator": term})
    return {"version": 2, "scratch": scratch, "stack_slots": slots, "blocks": blocks}
