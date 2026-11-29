#pragma once

#include "database.hpp"

#include <gtk/gtk.h>

#include <algorithm>
#include <cmath>
#include <vector>

struct RelationshipDiagram {
    static constexpr double pitchX = 252, pitchY = 104, cardWidth = 172;
    struct Edge { size_t source, target; };
    std::vector<Relation> tables;
    std::vector<Edge> edges;
    std::vector<GtkWidget*> cards;
    GtkWidget *canvas{}, *fixed{}, *scale{};
    double zoom = 1;

    size_t addTable(const Relation& table) {
        auto match = std::find_if(tables.begin(), tables.end(), [&](const Relation& item) {
            return item.schema == table.schema && item.name == table.name;
        });
        if (match != tables.end()) return match - tables.begin();
        tables.push_back(table);
        return tables.size() - 1;
    }

    void resize(double scale) {
        zoom = scale;
        auto width = static_cast<int>(zoom * pitchX * std::min<size_t>(3, tables.size()));
        auto height = static_cast<int>(zoom * pitchY * ((tables.size() + 2) / 3));
        gtk_drawing_area_set_content_width(GTK_DRAWING_AREA(canvas), width);
        gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(canvas), height);
        for (size_t i = 0; i < cards.size(); ++i) {
            gtk_widget_set_size_request(cards[i], zoom * cardWidth, zoom * 52);
            gtk_fixed_move(GTK_FIXED(fixed), cards[i], zoom * (x(i) - cardWidth / 2), zoom * (y(i) - 26));
        }
        gtk_widget_queue_draw(canvas);
    }

    static double x(size_t index) { return pitchX * (index % 3 + 0.5); }
    static double y(size_t index) { return pitchY * (index / 3 + 0.5); }

    void draw(GtkWidget* widget, cairo_t* cr) const {
        GdkRGBA color;
        gtk_widget_get_color(widget, &color);
        cairo_set_source_rgba(cr, color.red, color.green, color.blue, 0.72);
        cairo_scale(cr, zoom, zoom);
        cairo_set_line_width(cr, 1.5);
        for (const auto& edge : edges) {
            const auto fromX = x(edge.source), toX = x(edge.target);
            if (y(edge.source) == y(edge.target) && std::abs(fromX - toX) > pitchX) {
                const auto top = y(edge.target) - 26;
                cairo_move_to(cr, fromX, top);
                cairo_line_to(cr, fromX, top - 15);
                cairo_line_to(cr, toX, top - 15);
                cairo_line_to(cr, toX, top);
                cairo_move_to(cr, toX - 4, top - 7);
                cairo_line_to(cr, toX, top);
                cairo_line_to(cr, toX + 4, top - 7);
                continue;
            }
            const auto startX = fromX + (fromX > toX ? -1 : 1) * cardWidth / 2;
            const auto endX = toX + (fromX < toX ? -1 : 1) * cardWidth / 2;
            const auto startY = y(edge.source) - (edge.source == edge.target ? 11 : 0);
            const auto endY = y(edge.target) + (edge.source == edge.target ? 11 : 0);
            const auto controlX = fromX == toX ? startX + 29 : (startX + endX) / 2;
            const auto headX = endX + (controlX < endX ? -7 : 7);
            cairo_move_to(cr, startX, startY);
            cairo_curve_to(cr, controlX, startY, controlX, endY, endX, endY);
            cairo_move_to(cr, headX, endY - 4);
            cairo_line_to(cr, endX, endY);
            cairo_line_to(cr, headX, endY + 4);
        }
        cairo_stroke(cr);
    }
};
