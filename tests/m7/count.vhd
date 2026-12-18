-- M7 test design in VHDL (through ghdl-yosys-plugin): a loadable up/down counter with a
-- zero flag, a signed compare and a small register file.
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
entity count is
  port (clk : in std_logic; en : in std_logic; d : in std_logic_vector(7 downto 0);
        sel : in std_logic_vector(1 downto 0);
        q : out std_logic_vector(7 downto 0); z : out std_logic; neg : out std_logic;
        r : out std_logic_vector(7 downto 0));
end entity;
architecture rtl of count is
  signal c : unsigned(7 downto 0) := x"80";
  type regs_t is array (0 to 3) of std_logic_vector(7 downto 0);
  signal regs : regs_t := (others => (others => '0'));
begin
  process (clk) begin
    if rising_edge(clk) then
      if en = '1' then c <= c + unsigned(d); else c <= c - 1; end if;
      if d(7) = '1' then regs(to_integer(unsigned(sel))) <= std_logic_vector(c xor unsigned(d)); end if;
    end if;
  end process;
  q <= std_logic_vector(c);
  z <= '1' when c = 0 else '0';
  neg <= '1' when signed(c) < signed(d) else '0';
  r <= regs(to_integer(unsigned(sel)));
end architecture;
