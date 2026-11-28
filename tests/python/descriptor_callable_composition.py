class RawGetter:
    def __call__(self, descriptor, obj, owner):
        return descriptor, obj, owner

class Descriptor:
    __get__ = RawGetter()

class HasDescriptor:
    x = Descriptor()

obj = HasDescriptor()
binding = obj.x
descriptor = binding[0]
assert binding[1] is obj and binding[2] is HasDescriptor
assert HasDescriptor.x == (descriptor, None, HasDescriptor)
assert getattr(obj, "x") == (descriptor, obj, HasDescriptor)
assert hasattr(obj, "x")
