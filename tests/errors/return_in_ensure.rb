def f
  begin
    return 1
  ensure
    puts 2
  end
end
puts f
