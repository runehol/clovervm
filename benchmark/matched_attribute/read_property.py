class PropertySubject:
    def read_value(self):
        return self.stored

    def write_value(self, value):
        self.stored = value

    def delete_value(self):
        del self.stored

    value = property(read_value, write_value, delete_value)


def read(obj, n):
    total = 0
    for i in range(n):
        total += obj.value
    return total


def run(n):
    obj = PropertySubject()
    obj.stored = 1
    return read(obj, n)
