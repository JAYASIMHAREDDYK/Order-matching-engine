import pytest
import ome as m
from pathlib import Path
import csv


def test_engine():
    e = m.MatchingEngine()
    v = e.batch([m.Order(i, 100, 2, m.Side.SELL) for i in range(3)])
    assert [x.sequence for x in v] == [1, 2, 3]
    assert e.book.depth(m.Side.SELL) == [(100, 6)]
    e.modify(0, 100, 1)
    e.cancel(2)
    fills = e.submit(m.Order(5, 0, 4, m.Side.BUY, m.OrderType.MARKET))
    assert [
        (x.trade.passive_id, x.quantity) for x in fills if x.kind == m.Kind.Trade
    ] == [(0, 1), (1, 2)]
    assert fills[-1].kind == m.Kind.Expire
    assert e.book.best_ask() == 2**63 - 1
    assert v[0].sequence == 1


def test_consistency():
    e = m.MatchingEngine()
    for i in range(3):
        e.submit(m.Order(i, 100 + i, i + 1, m.Side.SELL))
    reports = e.submit(m.Order(7, 101, 3, m.Side.BUY, tif=m.TIF.FOK))
    got = [
        (x.sequence, x.trade.passive_id, x.trade.price, x.quantity) for x in reports[1:]
    ]
    with (Path(__file__).parent / "fills.csv").open() as f:
        assert got == [tuple(map(int, row)) for row in csv.reader(f)]


header = "timestamp_ns,sequence,action,side,price,quantity,order_id\n"


def test_mbo(tmp_path):
    p = tmp_path / "a.csv"
    p.write_text(
        header
        + "9007199254740993,1,ADD,B,100,2,1\n9007199254740993,2,ADD,B,100,3,2\n9007199254740994,3,UPDATE,B,100,0,1\n9007199254740995,4,RESET,,,,\n"
    )
    a, b, c, d = m.replay(p, "MBO", 100)
    assert a.timestamp_ns == 9007199254740993 and b.bids == ((100, 5),)
    assert c.orders == ((2, ("B", 100, 3)),) and not d.bids


def test_parquet(tmp_path):
    import pyarrow as pa
    import pyarrow.parquet as pq

    p = tmp_path / "a.parquet"
    pq.write_table(
        pa.table(
            dict(
                timestamp_ns=[1, 2],
                sequence=[4, 5],
                action=["SET"] * 2,
                side=["S"] * 2,
                price=[10] * 2,
                quantity=[5, 0],
            )
        ),
        p,
    )
    a, b = m.replay(p, "MBP")
    assert a.asks == ((10, 5),) and a.orders is None and not b.asks


@pytest.mark.parametrize(
    "bad",
    [
        "1,3,UPDATE,B,1,0,2",
        "0,2,UPDATE,B,1,0,2",
        "1,2,ADD,B,1,1,2",
        "1,2,UPDATE,B,1,0,3",
        "1,2,UPDATE,B,1,1.5,2",
        "1,2,UPDATE,B,1,-1,2",
    ],
)
def test_invalid(tmp_path, bad):
    p = tmp_path / "b.csv"
    p.write_text(header + "1,1,ADD,B,1,1,2\n" + bad)
    with pytest.raises(ValueError):
        list(m.replay(p, "MBO"))


def test_notebook():
    import json

    notebook = Path(__file__).parents[1] / "examples" / "replay.ipynb"
    scope = {}
    for cell in json.loads(notebook.read_text())["cells"]:
        if cell["cell_type"] == "code":
            exec("".join(cell["source"]), scope)


def test_invalid_mbp(tmp_path):
    p = tmp_path / "book.csv"
    p.write_text(header + "1,1,SET,B,1,2,9\n")
    with pytest.raises(ValueError):
        list(m.replay(p, "MBP"))
