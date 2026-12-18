i = 0
total = 0
while i < 5
  j = 0
  while true
    j += 1
    next if j == 2
    break if j > 4
    total += i * j
  end
  i += 1
end
puts total

def find_first(limit)
  n = 1
  while true
    if n * n > limit
      return n
    end
    n += 1
  end
end
puts find_first(200)

def classify(n)
  if n < 0
    -1
  elsif n == 0
    0
  else
    1
  end
end
puts classify(-5)
puts classify(0)
puts classify(8)

def pow2(n)
  r = 1
  while n > 0
    r = r * 2
    n -= 1
  end
  r
end
puts pow2(62)

def ack(m, n)
  if m == 0
    n + 1
  elsif n == 0
    ack(m - 1, 1)
  else
    ack(m - 1, ack(m, n - 1))
  end
end
puts ack(2, 3)
v = if pow2(3) == 8 then 111 else 222 end
puts v
