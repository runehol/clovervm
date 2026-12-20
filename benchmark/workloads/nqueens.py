def run(n):
    """Count every placement of n nonattacking queens on an n-by-n board."""
    columns = []
    descending = []
    ascending = []
    for _ in range(n):
        columns.append(False)
    for _ in range(2 * n - 1):
        descending.append(False)
        ascending.append(False)

    def place(row):
        if row == n:
            return 1

        solutions = 0
        for column in range(n):
            down = row - column + n - 1
            up = row + column
            if columns[column] or descending[down] or ascending[up]:
                continue

            columns[column] = True
            descending[down] = True
            ascending[up] = True
            solutions += place(row + 1)
            columns[column] = False
            descending[down] = False
            ascending[up] = False

        return solutions

    return place(0)
