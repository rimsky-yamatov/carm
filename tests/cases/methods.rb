def square(x)
  x * x
end

def max(a, b)
  if a > b
    return a
  end
  b
end

def fact(n)
  return 1 if n <= 1
  n * fact(n - 1)
end

def even?(n)
  n % 2 == 0
end

def collatz(n)
  steps = 0
  while n != 1
    if n % 2 == 0
      n = n / 2
    else
      n = 3 * n + 1
    end
    steps += 1
  end
  steps
end

def greet
  puts 7
end

def sum_to(n)
  s = 0
  i = 1
  while i <= n
    s += i
    i += 1
  end
  s
end

puts square(12)
puts max(3, 9)
puts max(9, 3)
puts fact(20)
puts collatz(27)
puts sum_to(100)
greet
puts square(max(2, 3)) + 1
if even?(10) && !even?(7)
  puts 1
end
b = 3 > 2
c = b == true
puts 1 if c
