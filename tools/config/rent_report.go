package config

import (
	"context"
	"encoding/json"
	"io"
	"strconv"
	"time"
)

// rentedRow is a rented row of the record as nova-config rented list --json prints its fields.
type rentedRow struct {
	Name        string `json:"name"`
	Provider    string `json:"provider"`
	ProviderID  string `json:"provider_id"`
	Market      string `json:"market"`
	SpotRequest string `json:"spot_request"`
	Address     string `json:"address"`
	User        string `json:"user"`
	Price       string `json:"price"`
	PriceFrom   string `json:"price_from"`
	Purpose     string `json:"purpose"`
	RentedBy    string `json:"rented_by"`
	RentedAt    string `json:"rented_at"`
	ReturnBy    string `json:"return_by"`
}

// bill is what a rented machine has cost by at: its hourly price times the hours since rented_at. Known is false
// when either is missing, and then the cost is not counted.
type bill struct {
	Name, Provider, ProviderID, Market, Price, PriceFrom, Purpose, ReturnBy string
	Hours, Rate, Cost                                                       float64
	Known, Past                                                             bool
}

func billOf(r rentedRow, at time.Time) bill {
	b := bill{Name: r.Name, Provider: r.Provider, ProviderID: r.ProviderID, Market: r.Market, Price: r.Price, PriceFrom: r.PriceFrom, Purpose: r.Purpose, ReturnBy: r.ReturnBy}
	t, terr := time.Parse(time.RFC3339, r.RentedAt)
	p, perr := strconv.ParseFloat(r.Price, 64)
	if terr == nil {
		b.Hours = max(at.Sub(t).Hours(), 0)
	}
	if perr == nil {
		b.Rate = p
	}
	if b.Known = terr == nil && perr == nil; b.Known {
		b.Cost = p * b.Hours
	}
	if t, err := time.Parse(time.RFC3339, r.ReturnBy); err == nil && at.After(t) {
		b.Past = true
	}
	return b
}

// listRented prints the rented rows of rows as at, as one JSON object.
func listRented(rows []rentedRow, at time.Time, w io.Writer) error {
	bills := []bill{}
	var total struct {
		Machines, Unknown, Past int
		Rate, Cost              float64
	}
	for _, r := range rows {
		b := billOf(r, at)
		bills = append(bills, b)
		total.Machines++
		total.Rate += b.Rate
		total.Cost += b.Cost
		if !b.Known {
			total.Unknown++
		}
		if b.Past {
			total.Past++
		}
	}
	return json.NewEncoder(w).Encode(map[string]any{"machines": bills, "total": total})
}

func rentReport(st *localStore, at time.Time, out io.Writer) error {
	rows, err := st.List(context.Background(), kinds["rented"])
	if err != nil {
		return err
	}
	items := make([]rentedRow, 0, len(rows))
	for _, row := range rows {
		f := row.F
		items = append(items, rentedRow{Name: row.Name, Provider: f["provider"], ProviderID: f["provider_id"], Market: f["market"], Price: f["price"], PriceFrom: f["price_from"], Purpose: f["purpose"], RentedAt: f["rented_at"], ReturnBy: f["return_by"]})
	}
	return listRented(items, at, out)
}
