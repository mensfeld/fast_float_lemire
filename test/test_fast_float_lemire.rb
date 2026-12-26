# frozen_string_literal: true

require 'minitest/autorun'
require 'fast_float_lemire'

class TestFastFloatLemire < Minitest::Test
  def test_version
    refute_nil FastFloatLemire::VERSION
  end

  def test_parse_simple_integer
    assert_equal 123.0, FastFloatLemire.parse('123')
  end

  def test_parse_simple_decimal
    assert_equal 1.5, FastFloatLemire.parse('1.5')
  end

  def test_parse_simple_decimal_bit_exact
    %w[
      7.56 4.69 1.14 1.118 8.806 10.274
      -7.56 -1.118 -10.274 +7.56
      0.0 -0.0 -0.000 0.001 007.56
    ].each do |string|
      assert_bit_exact(string)
    end
  end

  def test_parse_simple_decimal_digit_limits
    %w[999.999 -999.999 100.001 9999.999 999.9999 -1000.001 1.1185].each do |string|
      assert_bit_exact(string)
    end
  end

  def test_parse_simple_decimal_random
    random = Random.new(7_560)

    5_000.times do
      integer = Array.new(random.rand(1..3)) { random.rand(10) }.join
      fraction = Array.new(random.rand(1..3)) { random.rand(10) }.join

      assert_bit_exact("#{integer}.#{fraction}")
    end
  end

  def test_parse_negative
    assert_equal(-3.14, FastFloatLemire.parse('-3.14'))
  end

  def test_parse_scientific_notation
    assert_equal 1e10, FastFloatLemire.parse('1e10')
  end

  def test_parse_negative_exponent
    assert_equal 1e-10, FastFloatLemire.parse('1e-10')
  end

  def test_parse_decimal_exponent_minus107
    [
      '7.57E-105',
      '88.88487E-102',
      '-3.8257689089928e-94',
      '131e-107',
      '978e-107',
      '163579413e-107',
      '518015565829058e-107'
    ].each do |string|
      assert_bit_exact(string)
    end
  end

  def test_parse_pi
    assert_bit_exact('3.141592653589793')
  end

  def test_parse_e
    assert_bit_exact('2.718281828459045')
  end

  def test_parse_zero
    assert_equal 0.0, FastFloatLemire.parse('0')
    assert_equal 0.0, FastFloatLemire.parse('0.0')
  end

  def test_parse_infinity
    assert_equal Float::INFINITY, FastFloatLemire.parse('inf')
    assert_equal Float::INFINITY, FastFloatLemire.parse('Infinity')
    assert_equal(-Float::INFINITY, FastFloatLemire.parse('-inf'))
  end

  def test_parse_nan
    assert FastFloatLemire.parse('nan').nan?
    assert FastFloatLemire.parse('NaN').nan?
  end

  def test_parse_with_leading_whitespace
    assert_equal 1.5, FastFloatLemire.parse('  1.5')
  end

  def test_parse_with_plus_sign
    assert_equal 1.5, FastFloatLemire.parse('+1.5')
  end

  def test_parse_array
    result = FastFloatLemire.parse_array(['1.0', '2.0', '3.0'])
    assert_equal [1.0, 2.0, 3.0], result
  end

  def test_parse_array_empty
    assert_equal [], FastFloatLemire.parse_array([])
  end

  def test_parse_array_complex
    input = ['3.141592653589793', '2.718281828459045', '1.4142135623730951']
    result = FastFloatLemire.parse_array(input)

    input.each_with_index do |str, i|
      assert_bit_exact(str, result[i])
    end
  end

  def test_roundtrip
    values = [0.1, 0.2, 0.3, 1.0 / 3, Math::PI, Math::E, 1e10, 1e14, 1e-10]
    values.each do |v|
      parsed = FastFloatLemire.parse(v.to_s)
      assert_equal v, parsed, "Roundtrip failed for #{v}"
    end
  end

  def test_type_error_on_non_string
    assert_raises(TypeError) { FastFloatLemire.parse(123) }
    assert_raises(TypeError) { FastFloatLemire.parse(nil) }
  end

  def test_type_error_on_non_array
    assert_raises(TypeError) { FastFloatLemire.parse_array('not an array') }
  end

  private

  # == and eql? treat 0.0 and -0.0 as equal; pack('G') compares the bits.
  def assert_bit_exact(string, actual = FastFloatLemire.parse(string))
    assert_equal [Float(string)].pack('G'), [actual].pack('G'),
                 "#{string} did not parse bit-exactly"
  end
end
