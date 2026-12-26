// SPDX-License-Identifier: MIT
// Shifts the 57-bit device DNA out of DNA_PORT once after configuration.
// DNA_PORT CLK is clk / 16 (<= 100 MHz). READ and SHIFT change, and DOUT is sampled, on the falling
// phase of that clock, so both directions have half a DNA_PORT period of margin.
`timescale 1ns/1ps
`default_nettype none
module dna_reader (
  input  wire        clk,
  output reg         dna_clk   = 1'b0,
  output reg         dna_read  = 1'b0,
  output reg         dna_shift = 1'b0,
  input  wire        dna_dout,
  output reg  [56:0] dna       = 57'd0
);
  reg [3:0] div = 4'd0;
  reg [5:0] cnt = 6'd0;
  reg [1:0] st  = 2'd0;
  always @(posedge clk) begin
    div <= div + 1'b1;
    if (div == 4'd8) dna_clk <= 1'b1;
    if (div == 4'd0) begin
      dna_clk <= 1'b0;
      case (st)
        2'd0: begin dna_read <= 1'b1; st <= 2'd1; end
        2'd1: begin dna_read <= 1'b0; dna_shift <= 1'b1; dna <= {56'd0, dna_dout}; cnt <= 6'd1; st <= 2'd2; end
        2'd2: begin
          dna <= {dna[55:0], dna_dout};
          cnt <= cnt + 1'b1;
          if (cnt == 6'd56) begin dna_shift <= 1'b0; st <= 2'd3; end
        end
        default: ;
      endcase
    end
  end
endmodule
`default_nettype wire
