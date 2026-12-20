class PropertySubject:
    def read_value(self):
        return self.stored

    def write_value(self, value):
        self.stored = value

    def delete_value(self):
        del self.stored

    value = property(read_value, write_value, delete_value)


def write(obj, n):
    for i in range(n):
        obj.value = i


def run(n):
    obj = PropertySubject()
    obj.stored = -1
    write(obj, n)
    return obj.stored + 1
