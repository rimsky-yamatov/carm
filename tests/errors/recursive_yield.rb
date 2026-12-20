def f(n)
  yield n
  f(n - 1) { |x| yield x } if n > 0
end
f(2) { |v| puts v }
