n = 15
i = 1
while i <= n
  if i % 15 == 0
    puts 1515
  elsif i % 5 == 0
    puts 5
  elsif i % 3 == 0
    puts 3
  else
    puts i
  end
  i += 1
end
j = 10
until j <= 7
  puts j
  j -= 1
end
k = 0
while true
  k += 1
  next if k % 2 == 0
  break if k > 7
  puts k
end
unless k == 0
  puts 100
else
  puts 200
end
puts(if k > 3 then 1 else 2 end)
puts (k > 3 ? 10 : 20)
puts 1 if k == 9
puts 2 unless k == 9
