# ITCH 5.0: what is supported

Source: *Nasdaq TotalView-ITCH 5.0*, the document's newest revision entry is dated April 28, 2023 (the file was made on
2024-02-28). SHA-256 `45e0531d1b4b3beb886e9618b2ab824a5aa9bda3a99c0dff03509306e68aacc3`. Supplied by the owner on
2026-12-16 from the URL in the PRD. The document itself is not in this repository: it is Nasdaq's.

ITCH is outbound market data. It is not an order entry protocol, and nothing here can send an order.

**Decoded** means every field we return is checked and has a hand-written fixture. **Recognized** means the document
defines the type and it changes no displayed order, so it is safe to skip: only its length and common header are
checked. Any other type invalidates the channel, because it might change a book in a way we do not know.

| Type | Section | Message | Bytes | Support | Effect here |
|---|---|---|---|---|---|
| S | 1.1 | System event | 12 | decoded | `C` ends the day: any later message is refused. Others: none |
| R | 1.2.1 | Stock directory | 39 | symbol and locate only | the instrument exists, not trading yet |
| H | 1.2.2 | Trading action | 25 | state only, not the reason | trading, or not |
| Y | 1.2.3 | Reg SHO restriction | 20 | recognized | none |
| L | 1.2.4 | Market participant position | 26 | recognized | none |
| V, W | 1.2.5 | Market-wide circuit breaker | 35, 12 | recognized | none |
| K | 1.2.6 | IPO quoting period | 28 | recognized | none |
| J | 1.2.7 | LULD auction collar | 35 | recognized | none |
| h | 1.2.8 | Operational halt | 21 | decoded | for market `Q` only: trading, or not |
| A, F | 1.3 | Add order | 36, 40 | decoded | joins the back of its price level |
| E | 1.4.1 | Executed | 31 | decoded | quantity falls |
| C | 1.4.2 | Executed at another price | 36 | decoded | quantity falls; keeps price and the printable flag |
| X | 1.4.3 | Partly canceled | 23 | decoded | quantity falls, keeps its place |
| D | 1.4.4 | Deleted | 19 | decoded | removed |
| U | 1.4.5 | Replaced | 35 | decoded | old order removed, new one at the back, same side |
| P | 1.5.1 | Trade with a non-displayed order | 44 | decoded | a print; no book change |
| Q | 1.5.2 | Cross | 40 | decoded | a print; no book change. With zero shares: none |
| B | 1.5.3 | Broken trade | 19 | decoded | none on the book. A volume or price study must handle it itself |
| I | 1.6 | Order imbalance | 50 | recognized | none |
| N | 1.7 | Retail interest (ceased 2014) | 20 | recognized | none |
| O | 1.8 | Direct listing price discovery | 48 | recognized | none |

## Choices where the document is silent or only describes
- A message must have exactly its documented length.
- Refused: zero shares or order number zero in A, F, E, C, X, D, U (zero shares also in P); a timestamp of 24 hours or
  more; a price above the stated maximum of 200,000.0000; text that is not printable ASCII padded on the right.
- A symbol is checked against its locate number in every decoded message that carries both.
- A second directory message for the same pair is accepted and changes nothing.
- "Joins the back" of the queue, for adds and replaces, is our reading of price-time priority. The document describes
  which orders are displayed, not their order within a price.
- A stock trades here only if its last `H` says `T` and Nasdaq itself has not halted it with `h`. The hours of the day
  (`S` events) and circuit breaker status (`W`) are not part of that answer.

## Not supported
- Participant names (F) are decoded, but the books do not keep them.
- Starting in the middle of a day, or restarting from a snapshot. Nasdaq's snapshot service, GLIMPSE, has its own
  document, which we have not read. After a gap only the missing messages help.
- Transport other than MoldUDP64: SoupBinTCP, compression, and the file framing of Nasdaq's sample files.
- **No real Nasdaq data has been read.** All fixtures are invented values in the documented layout.
