# StockForge user manual

StockForge has two sides: a **storefront** for customers and an **admin console** for staff. Both run in an ordinary web browser.

| | Address (dev-HTTP setup) | Address (full HTTPS stack) |
|---|---|---|
| Storefront | http://localhost:8081/ | https://localhost:8443/ |
| Admin console | http://localhost:8081/admin/ | https://localhost:8443/admin/ |

To install and start the system, see [INSTALL.md](INSTALL.md). Demo accounts (after `scripts/reset-demo.sh`):

| Role | Email | Password |
|---|---|---|
| Admin | `admin@stockforge.test` | `Admin-Demo-2026!` |
| Customer | `ava@stockforge.test` | `Customer-Demo-2026!` |

---

## Part 1: Customers

![Storefront](img/storefront.jpg)

### Create an account and sign in
1. Choose **Create account**, then enter a display name, an email address and a password.
2. Choose **Sign in** on later visits. You stay signed in until you sign out or your session expires.
3. You can be signed in on up to 10 devices at once.

### Find a product
- Browse the catalogue, or use **Search products** (type at least one word of three or more letters).
- Open a product to see its price, description and stock status: in stock, low stock, or out of stock.

### Add to cart
1. On a product page, choose **Add to cart**. You must be signed in; otherwise the page asks you to sign in first.
2. Open **Cart** to change quantities or remove items.
3. Adding to the cart does **not** reserve stock. Stock is reserved at checkout.

### Check out
1. In the cart, choose **Checkout** and review the items and the total.
2. Confirm the order. The system reserves the stock and creates the order in the **Pending** state.
3. Clicking twice or retrying after a network problem never creates a second order.
4. If someone else bought the last unit first, you are told which item is unavailable and nothing is charged.

### Pay
Payments are **simulated**: no real money moves. On the order page, under **Payment**, choose:
- **Payment succeeds** to complete the order, or
- **Card is declined** to see a failed payment. You can try again.

Your stock is held for 15 minutes by default (the shop can change this). If you do not pay before the hold runs out, the order **expires** and the items return to the shelf.

### Track and cancel orders
Open **Orders** to see every order and its status:

| Status | Meaning |
|---|---|
| Pending | Stock is reserved; payment is due |
| Paid | Payment received; waiting for the shop to ship |
| Shipped | On its way |
| Delivered | Completed |
| Cancelled | You or the shop cancelled it; stock was released |
| Expired | Not paid in time; stock was released |

Use **Cancel order** while an order is still pending or paid and not yet shipped.

---

## Part 2: Administrators

Sign in at `/admin/` with an admin account. Customers who open this address see "Administrators only".

![Admin overview](img/admin-overview.jpg)

The left menu has six views: **Overview**, **Orders**, **Products**, **Customers**, **Audit**, **System**.

### Overview
Shows revenue over time, order counts, and a list of low or out-of-stock products with a **Restock** button. Orders waiting to ship can be marked shipped from here. The page refreshes by itself.

### Orders
- Filter the list by status.
- Open an order to see the customer, items, prices as of the time of purchase, payments and history.
- Move an order forward with **Mark shipped** and then mark it delivered. You can cancel an order that has not shipped; its stock is released.
- Only valid moves are offered; the system refuses impossible ones (for example, shipping an unpaid order).

### Products
- **Add product**: SKU (letters, digits, `-`, `_`; cannot be changed later), name, description, price in dollars, category and the starting stock. A SKU that already exists is rejected with a message on the SKU field.
- **Edit**: name, price, category, the low-stock warning level, and **Visible to shoppers**. Price changes affect new orders only. Existing orders keep the price they were placed at.
- **Stock**: add or remove units, with a reason (new stock arrived, or correction after a count). Stock cannot go below the amount reserved for open orders.
- **Delete**: permanently removes a product that has never appeared in any order. If it has order history, deletion is refused; clear **Visible to shoppers** to hide it instead.
- **Categories**: add or rename categories.
- Use the filters (all, low stock, out of stock), the category menu and the search box to find products.

### Customers
Lists customers with their order count and total spend. **Disable** signs the customer out everywhere at once and blocks sign-in; **Enable** reverses it. Their orders are kept. You cannot change your own account from this page.

### Audit
A read-only log of admin and order actions: who did what, to what, and when. Entries cannot be edited or removed.

### System
![Admin system view](img/admin-system.jpg)

Shows server health, request and error counts, database status and the **consistency check**. The check verifies ten rules about stock and orders (for example, reserved stock never exceeds stock on hand). Every row should read Pass. If one fails, see [OPERATIONS.md](OPERATIONS.md).

---

## Tips and common questions

| Question | Answer |
|---|---|
| I can't add an item to my cart | Sign in first. |
| "Out of stock" at checkout | Another customer bought the last units first. Nothing was charged. |
| My order vanished from "Pending" | It expired because it was not paid in time. Place it again. |
| I cannot delete a product | It is in an existing order. Hide it instead. |
| I see "Too many attempts" | You hit a rate limit (for example, too many sign-in or checkout attempts). Wait a little and try again. |
| The browser warns about the certificate | The HTTPS setup uses a self-signed development certificate. Accept it for local use, or use the HTTP setup on port 8081. |

For developers: [API.md](API.md), [ARCHITECTURE.md](ARCHITECTURE.md), [SECURITY.md](SECURITY.md).
