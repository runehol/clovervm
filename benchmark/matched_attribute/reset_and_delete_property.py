class PropertySubject:
    def read_value(self):
        return self.stored

    def write_value(self, value):
        self.stored = value

    def delete_value(self):
        del self.stored

    value = property(read_value, write_value, delete_value)


def reset_and_delete_through_descriptor(obj, n):
    for i in range(n):
        obj.stored = i
        del obj.value
    return -1 if hasattr(obj, "stored") else n


def run(n):
    return reset_and_delete_through_descriptor(PropertySubject(), n)
