keep = []
i = 0
while i < 20000
  s = "item #{i}"
  garbage = [i, "tmp #{i}", [i, i]]
  keep << s if i % 1000 == 0
  i += 1
end
p keep.length
puts keep[5]
puts keep[19]
total = 0
j = 0
while j < 50000
  a = [j, j + 1, j + 2]
  total += a[1]
  j += 1
end
puts total
big = []
k = 0
while k < 3000
  big << "s#{k}"
  k += 1
end
puts big.length
puts big[2999]
puts big[0] + big[1]
