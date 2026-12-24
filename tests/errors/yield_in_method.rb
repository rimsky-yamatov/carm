class A
  def pair
    yield 1
  end
end
A.new.pair { |x| puts x }
