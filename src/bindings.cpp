#include "matching_engine.hpp"
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>
namespace py = pybind11;
PYBIND11_MODULE(_core, m) {
    py::enum_<Side>(m, "Side").value("BUY", Side::BUY).value("SELL", Side::SELL);
    py::enum_<OrderType>(m, "OrderType")
        .value("LIMIT", OrderType::LIMIT)
        .value("MARKET", OrderType::MARKET)
        .value("CANCEL", OrderType::CANCEL);
    py::enum_<TIF>(m, "TIF").value("GTC", TIF::GTC).value("IOC", TIF::IOC).value("FOK", TIF::FOK);
    py::enum_<STP>(m, "STP")
        .value("Allow", STP::Allow)
        .value("RejectIncoming", STP::RejectIncoming);
    py::enum_<Kind>(m, "Kind")
        .value("Ack", Kind::Ack)
        .value("Reject", Kind::Reject)
        .value("Trade", Kind::Trade)
        .value("Cancel", Kind::Cancel)
        .value("Expire", Kind::Expire);
    py::enum_<Status>(m, "Status")
        .value("Accepted", Status::Accepted)
        .value("Invalid", Status::Invalid)
        .value("Duplicate", Status::Duplicate)
        .value("Unknown", Status::Unknown)
        .value("WouldCross", Status::WouldCross)
        .value("Unfilled", Status::Unfilled)
        .value("SelfTrade", Status::SelfTrade)
        .value("Exhausted", Status::Exhausted);
    py::class_<Order>(m, "Order")
        .def(py::init<uint64_t, int64_t, int64_t, Side, OrderType, TIF, bool, uint64_t>(),
             py::arg("order_id"), py::arg("price"), py::arg("quantity"), py::arg("side"),
             py::arg("type") = OrderType::LIMIT, py::arg("tif") = TIF::GTC,
             py::arg("post_only") = false, py::arg("owner") = 0)
        .def_readwrite("order_id", &Order::order_id)
        .def_readwrite("price", &Order::price)
        .def_readwrite("quantity", &Order::quantity)
        .def_readwrite("side", &Order::side)
        .def_readwrite("type", &Order::type)
        .def_readwrite("tif", &Order::tif)
        .def_readwrite("post_only", &Order::post_only)
        .def_readwrite("owner", &Order::owner);
    py::class_<Trade>(m, "Trade")
        .def_readonly("aggressor_id", &Trade::aggressor_id)
        .def_readonly("passive_id", &Trade::passive_id)
        .def_readonly("price", &Trade::price)
        .def_readonly("quantity", &Trade::quantity);
    py::class_<Event>(m, "Event")
        .def_readonly("sequence", &Event::sequence)
        .def_readonly("kind", &Event::kind)
        .def_readonly("status", &Event::status)
        .def_readonly("id", &Event::id)
        .def_readonly("quantity", &Event::quantity)
        .def_readonly("trade", &Event::trade);
    py::class_<OrderBook>(m, "OrderBook")
        .def(py::init<>())
        .def("best_bid", &OrderBook::best_bid)
        .def("best_ask", &OrderBook::best_ask)
        .def("depth", &OrderBook::depth, py::arg("side"), py::arg("limit") = 0);
    py::class_<MatchingEngine>(m, "MatchingEngine")
        .def(py::init<STP>(), py::arg("stp") = STP::Allow)
        .def_readonly("book", &MatchingEngine::book)
        .def("submit", &MatchingEngine::submit, py::return_value_policy::copy)
        .def("modify", &MatchingEngine::modify, py::return_value_policy::copy)
        .def("cancel", &MatchingEngine::cancel, py::return_value_policy::copy)
        .def("replace", &MatchingEngine::replace, py::return_value_policy::copy)
        .def("batch", [](MatchingEngine &e, const std::vector<Order> &orders) {
            std::vector<Event> result;
            for (auto &o : orders) {
                auto &v = e.submit(o);
                result.insert(result.end(), v.begin(), v.end());
            }
            return result;
        });
}
